#include "file_mutation_service.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
namespace mutation = pal::native_v1::execution::file_mutation;
namespace logical = pal::native_v1::execution::logical;
namespace text = pal::native_v1::execution::file_text;
using pal::native_v1::execution::OwnerCell;
#define CHECK(x)                                                                                                                                               \
  do {                                                                                                                                                         \
    if(!(x)) {                                                                                                                                                 \
      std::fprintf(stderr, "mutation %d: %s\n", __LINE__, #x);                                                                                                 \
      std::abort();                                                                                                                                            \
    }                                                                                                                                                          \
  } while(false)
int main() {
  uv_loop_t loop;
  CHECK(uv_loop_init(&loop) == 0);
  uv_fs_t temporary{};
  auto pattern = (std::filesystem::temp_directory_path() / "pal-mutation-XXXXXX").string();
  CHECK(uv_fs_mkdtemp(nullptr, &temporary, pattern.c_str(), nullptr) == 0);
  const std::filesystem::path root(temporary.path);
  uv_fs_req_cleanup(&temporary);
  const auto path = (root / "source").string();
  OwnerCell<logical::Store> owner;
  CHECK(owner.write([](logical::Store& s) { return s.begin({"scope", "input", 5}); }).code == logical::Code::ok);
  auto request = [&](std::string after, bool edit = false) {
    return mutation::Request{{1},
                             {{"scope", path, std::string(64, '0')}, {}},
                             {{path}, 0},
                             {edit ? 1u : 0u, path, {}, {std::move(after)}},
                             {{path}, {(root / "locks").string()}, 2, {}, {}, false}};
  };
  auto run = [&](mutation::Request q, int race = 0, bool cancelled = false) {
    auto control = pal::native_v1::execution::file_cancellation::make();
    CHECK(control);
    if(cancelled) control->cancel();
    logical::Receipt<mutation::Result> output{logical::Code::missing};
    bool done = false;
    // Fixture owners live until uv_run joins every owning job. Each callback
    // takes a scoped Lease loan; no loan escapes the callback.
    mutation::start(
        &loop, std::move(q), [&](mutation::Context& v) { return owner.read([&](logical::Store const& s) { return mutation::authorize(s, v); }); },
        [&](mutation::Context& v) {
          if(race == 1) CHECK(owner.write([](logical::Store& s) { return s.begin({"scope", "changed", 5}); }).code == logical::Code::ok);
          return owner.read([&](logical::Store const& s) { return mutation::admit(s, v); });
        },
        [&](mutation::Context& v) {
          if(race == 2) return logical::Status{logical::Code::allocation_failed};
          return owner.write([&](logical::Store& s) { return mutation::publish(s, v); });
        },
        [&](logical::Receipt<mutation::Result> result) noexcept {
          output = std::move(result);
          done = true;
        },
        control);
    uv_run(&loop, UV_RUN_DEFAULT);
    CHECK(done && output.code == logical::Code::ok);
    return std::move(output.value);
  };
  auto result = run(request("a\nb\n"));
  CHECK(result.context && result.context->failure == mutation::Failure::none && result.context->created && result.context->effect.applied);
  CHECK(text::view(result.context->plan.content) == "a\nb\n");
  CHECK(result.context->flow.state() == mutation::Flow::State::Published);
  auto digest = std::string(result.context->plan.after_digest.data(), 64);
  CHECK(owner.read([&](logical::Store const& s) { return s.file_snapshot({"scope", path, digest}); }).value);
  // A snapshot alone grants no overwrite permission; only actual delivery ACK.
  result = run(request("unauthorized"));
  CHECK(result.context->failure == mutation::Failure::not_read && !result.context->effect.work_started);
  auto acknowledge = [&](std::string const& bytes, bool full = true) {
    auto digest = text::digest(bytes);
    text::Lines lines;
    CHECK(lines.build(bytes));
    logical::Delivery delivery{"read", path, std::string(digest.data(), 64), static_cast<logical::Line>(lines.values.size), {}, bytes.empty(), full};
    if(!bytes.empty()) delivery.spans.push_back({1, full ? static_cast<logical::Line>(lines.values.size) : 1, 0, 1, 1});
    CHECK(owner.write([&](logical::Store& s) { return s.record({"scope", delivery}); }).code == logical::Code::ok);
  };
  acknowledge("a\nb\n");
  result = run(request("revision must refuse"), 1);
  CHECK(result.context->failure == mutation::Failure::owner && result.context->owner_code == logical::Code::stale && !result.context->effect.work_started);
  acknowledge("a\nb\n");
  auto edit = request("", true);
  edit.text.edits = {{{"b"}, {"new"}, false, true}};
  result = run(std::move(edit));
  CHECK(result.context->failure == mutation::Failure::none && result.context->effect.applied && text::view(result.context->plan.content) == "a\nnew\n");
  acknowledge("a\nnew\n");
  result = run(request("retained on publication failure"), 2);
  CHECK(result.context->failure == mutation::Failure::owner && result.context->owner_code == logical::Code::allocation_failed);
  CHECK(result.context->effect.applied && result.context->effect.directory_synced && result.context->effect.work_started);
  std::ifstream current(path);
  std::string content((std::istreambuf_iterator<char>(current)), {});
  CHECK(content == "retained on publication failure");
  result = run(request("cancelled"), 0, true);
  CHECK(!result.context && result.cancellation != pal::native_v1::execution::file_cancellation::Kind::none);
  CHECK(uv_loop_close(&loop) == 0);
  std::error_code cleanup;
  std::filesystem::remove_all(root, cleanup);
  CHECK(!cleanup);
}
