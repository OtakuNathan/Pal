#include "package_job_work.hpp"
#include <uv.h>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>
namespace pkg = pal::native_v1::config::packages;
using namespace pkg::job;
namespace fs = std::filesystem;
namespace lane = pal::native_v1::bootstrap::plugin_inventory_work;
struct Mailbox {
  uv_thread_t thread = uv_thread_self();
  mutable std::optional<Stored> receipt;
  void post(Stored value) const {
    auto current = uv_thread_self();
    assert(uv_thread_equal(&thread, &current) && !receipt);
    receipt.emplace(std::move(value));
  }
};
static Stored write_job(std::string root, Write request) {
  uv_loop_t loop{};
  assert(uv_loop_init(&loop) == 0);
  lane::WriteSlot slot;
  Mailbox box;
  auto port = lease::access::make_ro(std::as_const(slot));
  auto done = [sink = lease::access::make_ro(std::as_const(box))](Stored value) { sink->post(std::move(value)); };
  assert(lane::submit_write(loop, port, root, request, done) == pal::native_v1::Enqueue::queued);
  assert(!box.receipt);
  assert(lane::submit_write(loop, port, root, request, done) == pal::native_v1::Enqueue::full);
  assert(uv_run(&loop, UV_RUN_DEFAULT) == 0 && box.receipt);
  assert(uv_loop_close(&loop) == 0);
  return std::move(*box.receipt);
}
static void check(std::string root, std::string id, bool failure, bool bound, bool notify_error, int timing) {
  Owner owner;
  auto opening = std::get<Write>(owner.begin({id, Prepare{"sample", pkg::Kind::plugin}, 1000, bound, 1.0}).action);
  assert(owner.active());
  assert(std::get<Rejected>(owner.elapsed({id}).action) == Rejected::stale);
  auto first = write_job(root, opening);
  assert(first.publication == Publication::durable);
  assert(write_job(root, opening).publication == Publication::absent);
  assert(std::get<Rejected>(owner.stored({id, 2, Publication::durable}).action) == Rejected::stale);
  auto launch = std::get<Launch>(owner.stored(first).action);
  assert(launch.wait_ms == 1000 && launch.id == id);
  assert(std::get<Rejected>(owner.stored(first).action) == Rejected::stale);
  Completed finished{id, failure ? pkg::Outcome{pkg::Failure{"dependency missing"}} : pkg::Outcome{Json{{"activation", "installed_inactive"}}}, 2.0};
  assert(std::get<Rejected>(owner.completed({"foreign", Json::object(), 2.0}).action) == Rejected::stale);
  Step save{Pending{}};
  if(timing) {
    auto handoff = std::get<Write>(owner.elapsed({id}).action);
    if(timing == 2) assert(std::holds_alternative<Pending>(owner.completed(finished).action));
    auto reply = owner.stored(write_job(root, handoff));
    assert(reply.handle && reply.handle->at("status") == "running" && reply.handle->at("notification") == (bound ? "scheduled" : "unavailable"));
    auto running = std::get<Json>(pkg::inspect(root, pkg::Jobs{id}, id));
    assert(running["jobs"][0] == *reply.handle);
    save = timing == 2 ? std::move(reply) : owner.completed(finished);
  } else save = owner.completed(finished);
  assert(std::get<Rejected>(owner.elapsed({id}).action) == Rejected::stale);
  assert(std::get<Rejected>(owner.completed(finished).action) == Rejected::stale);
  auto write = std::get<Write>(save.action);
  auto status = owner.stored(write_job(root, write));
  assert(write_job(root, write).publication == Publication::absent);
  if(bound && timing) {
    auto notify = std::get<Notify>(status.action);
    assert(notify.record["notification"] == "pending");
    Delivery ack{id, {}};
    if(notify_error) ack.error = pkg::Failure{"channel unavailable"};
    auto update = std::get<Write>(owner.delivered(ack).action);
    assert(std::get<Rejected>(owner.delivered(ack).action) == Rejected::stale);
    status = owner.stored(write_job(root, update));
  }
  assert(!owner.active());
  auto terminal = std::get<Closed>(status.action).record;
  assert(terminal["status"] == (failure ? "failed" : "ready"));
  assert(terminal["notification"] == (!timing ? "not_needed" : !bound ? "unavailable" : notify_error ? "failed" : "queued"));
  assert(terminal.contains("notification_error") == bool(timing && bound && notify_error));
  assert(!terminal.contains("next_step"));
  auto disk = std::get<Json>(pkg::inspect(root, pkg::Jobs{id}));
  assert(disk["jobs"][0] == terminal);
  std::cout << terminal.dump() << '\n';
}
int main() {
  char path[] = "/tmp/pal-pkg-XXXXXX";
  auto* directory = mkdtemp(path);
  assert(directory);
  std::string root = directory;
  unsigned serial = 0;
  for(int timing : {0, 1, 2})
    for(bool fail : {false, true})
      for(bool bound : {false, true})
        for(bool notice : {false, true}) {
          if(notice && (!timing || !bound)) continue;
          char id[33];
          std::snprintf(id, sizeof id, "%032x", ++serial);
          check(root, id, fail, bound, notice, timing);
        }
  std::string id(32, 'b');
  Owner job;
  auto open = std::get<Write>(job.begin({id, Uninstall{"x", false}, 0, false, 0}).action);
  assert(std::holds_alternative<Launch>(job.stored(write_job(root, open)).action));
  auto handoff = std::get<Write>(job.elapsed({id}).action);
  auto miss = job.stored({id, handoff.revision, Publication::absent, pkg::Failure{"disk full", ENOSPC}});
  assert(!miss.handle && miss.storage_error && job.active());
  auto save = std::get<Write>(job.completed({id, Json::object(), 3.0}).action);
  auto file = root + "/packages/jobs/" + id + ".json";
  std::ofstream(file) << "{}";
  auto stale = job.stored(write_job(root, save));
  assert(stale.storage_error && stale.storage_error->system == ESTALE && !job.active() && std::holds_alternative<Unconfirmed>(stale.action));
  assert(::unlink(file.c_str()) == 0 && ::symlink("/dev/null", file.c_str()) == 0);
  assert(write_job(root, save).publication == Publication::absent);
  Owner unavailable;
  auto refused = unavailable.stored(write_job(root, std::get<Write>(unavailable.begin({id, Install{"x"}, 0, true, 0}).action)));
  assert(std::holds_alternative<Unconfirmed>(refused.action) && refused.storage_error && !unavailable.active());
  std::error_code ec;
  fs::remove_all(root, ec);
  assert(!ec);
}
