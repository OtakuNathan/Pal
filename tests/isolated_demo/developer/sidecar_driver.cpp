#include <pal_native/transfer.hpp>
#include <utility>
#include <pal_native/loop_commands.hpp>
#include "fixture_worker.hpp"
#include <iostream>
#include <iomanip>
#include <lease/lease.hpp>
#include <pal_native/json_write.hpp>
#include "sidecar_session.hpp"
#include "scoped_models.hpp"
#include <filesystem>
#include "sidecar_result.hpp"
#include "sidecar_events.hpp"
#include "workflow_review.hpp"
#include "../../../src/plugins/device_declaration.hpp"
#include "sidecar_device.hpp"

namespace native = pal::native_v1;
namespace wire_json = native::wire_json;
namespace launch = pal::native_v1::bootstrap::sidecar_launch;
#include "plugin_transport.hpp"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <numeric>
namespace transfer = pal::native_v1::transfer;
namespace transport = pal::native_v1::bootstrap::plugin_transport;
namespace child = pal::native_v1::bootstrap::plugin_child;
namespace api = pal::native_v1::sidecar;
namespace service = pal::native_v1::config::plugin_service;
using namespace transport;
struct Counter final {
  int value{};
  native::LoopCommands<Counter> events{lease::access::make_rw(*this)};
  void add(int delta) noexcept { value += delta; }
  auto adjust(int delta) const noexcept {
    return [port = events.port(), delta]() noexcept { port->call<&Counter::add>(delta); };
  }
};
struct Fixture {
  uv_loop_t loop{};
  child::Child process;
  Channel port;
  bool exited{};
  std::vector<api::Receipt> results;
  template <class M> void start(std::string payload, transport::Deadline timeout) {
    assert(!port.request<M>(transfer::move(payload), timeout, Done{[this](Reply reply) {
                              assert(std::holds_alternative<Bytes>(reply));
                              auto result = rpc::decode_response<M>(wire::view(std::get<Bytes>(reply)), limits);
                              assert(result && result.value.attachment == process.generation());
                              results.push_back(transfer::move(result).value);
                            }}));
  }
  template <class M> api::Receipt call(std::string payload, bool accepted) {
    auto prior = results.size();
    start<M>(transfer::move(payload), 6000);
    while(results.size() == prior) assert(uv_run(&loop, UV_RUN_ONCE) || results.size() != prior);
    assert(results.back().accepted == accepted);
    return results.back();
  }
  // Send complete batches through the same channel and Python SDK used by
  // the conformance fixture. Validate every receipt outside the timed region.
  void benchmark(std::size_t bytes, unsigned width) {
    assert(width && width <= 28);
    std::vector<std::string> values, requests;
    for(unsigned i = 0; i < width; ++i) {
      values.emplace_back(bytes, char('a' + i));
      requests.push_back(R"({"alias":"echo","canonical":"fixture.echo","arguments":{"value":")" + values.back() + R"("}})");
    }
    std::vector<std::uint64_t> samples;
    constexpr unsigned warm = 10, count = 200;
    auto first = results.back().serial + 1;
    results.reserve(width);
    for(unsigned i = 0; i < warm + count; ++i) {
      results.clear();
      auto before = uv_hrtime();
      for(auto it = requests.begin(); it != requests.end(); ++it) start<api::Invoke>(*it, 6000);
      while(results.size() < width) assert(uv_run(&loop, UV_RUN_ONCE));
      if(i >= warm) samples.push_back(uv_hrtime() - before);
      unsigned seen{};
      for(auto item = results.begin(); item != results.end(); ++item) {
        auto slot = item->serial - first;
        assert(item->accepted && slot < width && !(seen & (1u << slot)));
        seen |= 1u << slot;
        assert(item->body.find(values[slot]) != std::string::npos);
      }
      first += width;
    }
    std::ranges::sort(samples);
    auto ns = std::accumulate(samples.begin(), samples.end(), std::uint64_t{});
    std::cout << R"({"bytes":)" << bytes << R"(,"width":)" << width << R"(,"batches":)" << count << std::fixed << std::setprecision(2) << R"(,"batch_p50_us":)"
              << static_cast<double>(samples[count / 2 - 1]) / 1e3 << R"(,"batch_p95_us":)" << static_cast<double>(samples[count * 95 / 100 - 1]) / 1e3
              << R"(,"batch_p99_us":)" << static_cast<double>(samples[count * 99 / 100 - 1]) / 1e3 << R"(,"calls_per_s":)" << std::setprecision(0)
              << width * count * 1e9 / static_cast<double>(ns) << "}\n";
    // A normal control request gives the next run the last issued serial.
    call<api::ProbeIdle>({}, true);
  }
  void run(std::string python, std::string path, std::string script, bool sandbox, bool measure) {
    assert(!uv_loop_init(&loop));
    auto pair = std::get<Pair>(open_pair());
    auto step = process.launch();
    assert(!port.bind(&loop, pair.host.take(), step.generation));
    child::Launch command{python, {"-B", script}, {"PYTHONPATH=" + path}, *pair.child};
    auto cfg = launch::configure({{"sandbox", sandbox ? "platform" : "off"}}, false);
    auto policy = std::get<launch::Policy>(cfg);
    launch::Grants grants;
    if(sandbox) {
      auto split = path.find(':');
      auto venv = std::filesystem::path(python).parent_path().parent_path();
      grants.mounts.assign({{venv.string(), "/pal/runtime"},
                            {std::filesystem::canonical(path.substr(split + 1) + "/pal").string(), "/pal/pal"},
                            {path.substr(0, split) + "/_pal_sidecar.so", "/pal/_pal_sidecar.so"},
                            {std::filesystem::canonical(script).string(), "/pal/fixture.py"}});
      lease::access::make_rw(command).assign(child::Launch{"/pal/runtime/bin/python", {"-B", "/pal/fixture.py", "sandbox"}, {}, *pair.child});
    }
    auto plan = launch::local(transfer::move(command), policy, transfer::move(grants));
    assert(!process.spawn(&loop, step, std::get<child::Launch>(transfer::move(plan)), [this](child::Exit exit) {
      assert(exit.status == 0 && !exit.signal);
      assert(process.exited(exit.generation, uv_now(&loop)).action == service::Action::detached);
      exited = true;
    }));
    pair.child.reset();
    auto hello = call<api::Handshake>("fixture", true);
    assert(hello.body == "fixture");
    assert(process.authenticate(hello.attachment, uv_now(&loop)).action == service::Action::available);
    auto contract = call<api::Describe>({}, true).body;
    assert(contract.find("fixture.echo") != std::string::npos);
    auto invoke = [](std::string value) { return R"({"alias":"echo","canonical":"fixture.echo","arguments":{"value":")" + value + R"("}})"; };
    start<api::Invoke>(invoke("first"), std::nullopt);
    if(std::getenv("PAL_TEST_LONG_SIDECAR")) {
      const auto until = uv_now(&loop) + 122000;
      while(uv_now(&loop) < until) {
        assert(uv_run(&loop, UV_RUN_NOWAIT));
        assert(port.connected() && port.pending() == 1);
        uv_sleep(10);
      }
    }
    start<api::Invoke>(invoke("second"), 6000);
    while(results.size() < 4) assert(uv_run(&loop, UV_RUN_ONCE));
    assert(results[2].serial == 4 && results[2].body.find("second") != std::string::npos);
    assert(results[3].serial == 3 && results[3].body.find(R"("delivery_token":"3")") != std::string::npos);
    assert(call<api::ProbeIdle>({}, true).body == "false");
    call<api::Drain>("", false);
    call<api::Acknowledge>("3", false);
    call<api::Commit>("3", true);
    call<api::Commit>("3", false);
    call<api::Acknowledge>("3", true);
    call<api::Invoke>(invoke("verify"), true);
    call<api::Invoke>(R"({"alias":"echo","canonical":"fixture.echo","arguments":{"value":7}})", false);
    assert(call<api::ProbeIdle>({}, true).body == "true");
    auto previous = results.size();
    auto cancelled = results.back().serial + 1;
    start<api::Invoke>(invoke("wait"), std::nullopt);
    start<api::Cancel>(std::to_string(cancelled), 6000);
    while(results.size() < previous + 2) assert(uv_run(&loop, UV_RUN_ONCE));
    for(auto i = previous; i < results.size(); ++i) {
      if(results[i].serial == cancelled) assert(!results[i].accepted && results[i].body == "cancelled_check_effect");
      else assert(results[i].accepted && results[i].serial == cancelled + 1);
    }
    assert(call<api::ProbeIdle>({}, true).body == "true");
    if(measure) {
      for(auto bytes : {1024u, 65536u})
        for(auto width : {1u, 16u}) benchmark(bytes, width);
    }
    call<api::Drain>({}, true);
    call<api::Invoke>(invoke("late"), false);
    assert(process.stop(step.generation).action == service::Action::terminate);
    call<api::Shutdown>({}, true);
    port.close();
    uv_run(&loop, UV_RUN_DEFAULT);
    assert(exited);
    assert(!uv_loop_close(&loop));
    namespace host = pal::native_v1::bootstrap::sidecar_host;
    if(sandbox) return;
    host::OwnerLoop owner;
    assert(!uv_loop_init(&owner.loop));
    {
      auto port = owner.port();
      host::Declaration plugin{"fixture", host::Json::parse(contract), {python, {"-B", script}, {"PYTHONPATH=" + path}}, policy, {}};
      plugin.policy.idle_timeout_seconds = 1;
      host::Session session(port, plugin);
      Counter opened;
      for(unsigned i = 0; i < 8; ++i)
        session.activate(host::Notify{[seen = opened.adjust(1)](int rc) {
          assert(!rc);
          seen();
        }});
      while(opened.value < 8) assert(uv_run(&owner.loop, UV_RUN_ONCE));
      auto first = session.attachment();
      assert(session.active() && first == 1);
      // A malformed payload may retract its own token, never a prior claim.
      auto bad_receipt = [first, access = session.port()]() {
        return host::decode("fixture", access, api::Receipt{first, 1, true, R"({"delivery_token":"broken","ok":true})"});
      };
      auto rejected = bad_receipt();
      assert(std::get<host::RejectedDelivery>(rejected).token == "broken");
      assert(session.reserved("broken"));
      auto duplicate = bad_receipt();
      auto denied = std::get<pal::native_v1::bootstrap::ToolFacetInvokeReply>(transfer::move(duplicate));
      assert(!denied.ok && !denied.delivery_token && session.reserved("broken"));
      session.settle("broken");
      auto good = host::decode("fixture", session.port(),
                               api::Receipt{first, 2, true, R"({"delivery_token":"ready","ok":true,"effect":"none","retry":null,"content":"accepted"})"});
      auto accepted = std::get<pal::native_v1::bootstrap::ToolFacetInvokeReply>(transfer::move(good));
      assert(accepted.ok && accepted.content == "accepted" && accepted.delivery_token == "fixture:1:ready");
      assert(session.reserved("ready"));
      session.settle("ready");
      Counter notified;
      session.request<api::Invoke>(invoke("quick"), std::nullopt, transport::ResponsePort{[seen = notified.adjust(1)](Response response) {
                                     assert(std::get<api::Receipt>(response).accepted);
                                     seen();
                                   }});
      while(!notified.value) assert(uv_run(&owner.loop, UV_RUN_ONCE));
      session.hold();
      session.probe(host::Notify{[](int rc) { assert(rc == UV_EBUSY); }});
      session.release();
      assert(session.reserve("pending"));
      session.probe(host::Notify{[](int rc) { assert(rc == UV_EBUSY); }});
      session.settle("pending");
      auto end = port->now() + 1050;
      while(port->now() < end) {
        uv_sleep(10);
        uv_update_time(&owner.loop);
      }
      session.tick();
      while(!session.dormant()) assert(uv_run(&owner.loop, UV_RUN_ONCE) || session.dormant());
      session.activate(host::Notify{[seen = opened.adjust(1)](int rc) {
        assert(!rc);
        seen();
      }});
      while(opened.value < 9) assert(uv_run(&owner.loop, UV_RUN_ONCE));
      assert(session.active() && session.attachment() != first);
      session.retire(host::Notify{[seen = opened.adjust(-1)](int rc) {
        assert(!rc);
        seen();
      }});
      while(opened.value > 8) assert(uv_run(&owner.loop, UV_RUN_ONCE) || opened.value == 8);
      // Stop between the transport failure and the next reap tick. The
      // child may exit from EOF or be killed before seeing EOF.
      for(bool unsettled : {false, true}) {
        session.activate(host::Notify{[seen = opened.adjust(1)](int rc) {
          assert(!rc);
          seen();
        }});
        while(opened.value < 9) assert(uv_run(&owner.loop, UV_RUN_ONCE));
        if(unsettled) assert(session.reserve("unresolved"));
        session.port()->protocol_error(session.attachment());
        assert(!session.active());
        session.retire(host::Notify{[seen = opened.adjust(-1), unsettled](int rc) {
          assert(rc == (unsettled ? UV_EIO : 0));
          seen();
        }});
        while(opened.value > 8) assert(uv_run(&owner.loop, UV_RUN_ONCE) || opened.value == 8);
        assert(session.dormant());
      }
      wire_json::put(&plugin.contract["tools"][0], "description", "stale");
      host::Session stale(port, plugin);
      stale.activate(host::Notify{[seen = opened.adjust(-1)](int rc) {
        assert(rc == UV_EPROTO);
        seen();
      }});
      uv_run(&owner.loop, UV_RUN_DEFAULT);
      assert(stale.dormant() && opened.value == 7);
    }
    uv_run(&owner.loop, UV_RUN_DEFAULT);
    assert(!uv_loop_close(&owner.loop));
  }
};
void reject_bad_correlation(bool stale) {
  uv_loop_t loop{};
  assert(!uv_loop_init(&loop));
  auto pair = std::get<Pair>(open_pair());
  Channel port;
  assert(!port.bind(&loop, pair.host.take(), 7));
  Counter failed;
  auto done = [arrive = failed.adjust(1)](Reply result) {
    auto trouble = std::get<Trouble>(result);
    assert(trouble.submitted && trouble.system == UV_EPROTO);
    arrive();
  };
  assert(!port.request<api::Invoke>("one", 3000, Done{done}));
  assert(!port.request<api::Invoke>("two", 3000, Done{done}));
  for(int i = 0; i < 2; ++i) {
    assert(uv_run(&loop, UV_RUN_ONCE));
    Bytes frame(rpc::header_size);
    assert(::recv(*pair.child, frame.data(), frame.size(), MSG_WAITALL) == ssize_t(frame.size()));
    auto length = wire::detail::little_endian_io<std::uint32_t>::load(frame.data() + 20);
    frame.resize(frame.size() + length);
    assert(::recv(*pair.child, frame.data() + rpc::header_size, length, MSG_WAITALL) == length);
    auto decoded = api::decode(wire::view(frame));
    assert(decoded && decoded.value.serial == std::uint64_t(i + 1));
  }
  Bytes bad;
  assert(api::respond(&bad, api::Invoke::id, {stale ? 6u : 7u, stale ? 1u : 99u, true, "bad"}) == wire::errc::ok);
  assert(::write(*pair.child, bad.data(), bad.size()) == ssize_t(bad.size()));
  uv_run(&loop, UV_RUN_DEFAULT);
  assert(failed.value == 2 && port.disconnect_code() == UV_EPROTO);
  assert(port.request<api::Invoke>("", 1000, Done{done}) == UV_ENOTCONN);
  port.close();
  uv_run(&loop, UV_RUN_DEFAULT);
  assert(!uv_loop_close(&loop));
}
struct DeadlineTest final {
  Channel port;
  int completed{}, expired{};
  native::LoopCommands<DeadlineTest> events{lease::access::make_rw(*this)};
  void complete(Response reply) {
    assert(std::get<api::Receipt>(reply).accepted);
    ++completed;
  }
  void timeout(Response reply) {
    auto error = std::get<Trouble>(reply);
    assert(error.submitted && error.system == UV_ETIMEDOUT);
    ++expired;
    assert(port.exchange<api::Decision>("resume", std::nullopt, receiver<&DeadlineTest::complete>()) == 3);
  }
  template <auto Method> ResponsePort receiver() const {
    return ResponsePort{[target = events.port()](Response reply) { target->call<Method>(transfer::move(reply)); }};
  }
  void run() {
    uv_loop_t loop{};
    assert(!uv_loop_init(&loop));
    auto pair = std::get<Pair>(open_pair());
    assert(!port.bind(&loop, pair.host.take(), 7));
    assert(port.exchange<api::Invoke>("slow", std::nullopt, receiver<&DeadlineTest::complete>()) == 1);
    assert(port.exchange<api::ProbeIdle>("", 100, receiver<&DeadlineTest::timeout>()) == 2);
    while(!expired) assert(uv_run(&loop, UV_RUN_ONCE));
    assert(port.connected() && !port.disconnect_code() && !completed);
    assert(uv_run(&loop, UV_RUN_ONCE));
    auto reply = [fd = *pair.child](auto method, std::uint64_t serial) {
      Bytes bytes;
      assert(api::respond(&bytes, method, {7, serial, true, "ok"}) == wire::errc::ok);
      assert(::write(fd, bytes.data(), bytes.size()) == ssize_t(bytes.size()));
    };
    reply(api::ProbeIdle::id, 2);
    reply(api::Decision::id, 3);
    reply(api::Invoke::id, 1);
    while(port.pending()) uv_run(&loop, UV_RUN_ONCE);
    assert(port.connected() && expired == 1 && completed == 2);
    port.close();
    uv_run(&loop, UV_RUN_DEFAULT);
    assert(!uv_loop_close(&loop));
  }
};
void pressure() {
  uv_loop_t loop{};
  assert(!uv_loop_init(&loop));
  auto pair = std::get<Pair>(open_pair());
  Channel port;
  assert(!port.bind(&loop, pair.host.take(), 1));
  Counter calls;
  auto done = [arrive = calls.adjust(1)](Reply reply) {
    auto error = std::get<Trouble>(reply);
    assert(!error.submitted && error.system == UV_ECANCELED);
    arrive();
  };
  for(int i = 0; i < 28; ++i) assert(!port.request<api::Invoke>("", 1000, Done{done}));
  assert(port.request<api::Invoke>("", 1000, Done{done}) == UV_EBUSY);
  assert(port.request<api::Deadline>("", 1000, Done{done}) == UV_EBUSY);
  assert(port.request<api::Task>("", 1000, Done{done}) == UV_EBUSY);
  assert(port.request<api::Recall>("", 1000, Done{done}) == UV_EBUSY);
  for(int i = 0; i < 4; ++i) assert(!port.request<api::Cancel>("1", 1000, Done{done}));
  assert(port.request<api::Cancel>("1", 1000, Done{done}) == UV_EBUSY);
  port.close();
  assert(calls.value == 32);
  uv_run(&loop, UV_RUN_DEFAULT);
  assert(!uv_loop_close(&loop));
}
void device_declarations() {
  namespace p = native::config::plugins;
  using enum native::plugins::DeviceService;
  p::ManifestFacts manifest{p::Source::third_party, "device", "device", "1.0"};
  auto service = [m = &manifest] { return native::plugins::device_service(lease::access::make_ro(std::as_const(*m))); };
  assert(service() == observer);
  manifest.requires_ports.assign({"core:control", "execution:extensions"});
  assert(service() == replacement);
  manifest.interfaces.assign({"observer.v1"});
  assert(!service());
  manifest.interfaces.assign({"execution.v1"});
  assert(service() == replacement);
  manifest.requires_ports.push_back("core:control");
  assert(!service());
  manifest.requires_ports.assign({"emotion:emotion", "channel:channel"});
  manifest.interfaces.assign({"observer.v1"});
  assert(!service());
  manifest.requires_plugins.push_back("emotion");
  assert(!service());
  manifest.requires_ports.assign({"emotion:emotion"});
  assert(service() == observer);
  manifest.requires_plugins.push_back("emotion");
  assert(!service());
  manifest.requires_plugins.clear();
  assert(!service());
  manifest.requires_ports.assign({"channel:channel"});
  assert(!service());
  manifest.interfaces.assign({"observer.v2"});
  manifest.requires_ports.clear();
  assert(!service());
  manifest.interfaces.assign({"workflows.background.v1"});
  manifest.requires_plugins.clear();
  manifest.requires_ports.assign({"core:control"});
  assert(!service());
  manifest.source = p::Source::first_party;
  assert(service() == workflow);
  manifest.interfaces.assign({"memory.maintenance.v1"});
  manifest.requires_ports.assign({"l3.db:provider:db", "core:control", "memory:memory", "llm:llm"});
  manifest.requires_plugins.assign({"db"});
  assert(service() == maintenance);
  manifest.requires_plugins.assign({"different"});
  assert(!service());
}
void event_ownership() {
  namespace b = pal::native_v1::bootstrap;
  namespace host = b::sidecar_host;
  using J = host::Json;
  auto packet = J::array({"claim", "id", J::array({"observation", "ready"}), "", "", "", ""});
  auto result = host::read_event(packet, false, nullptr, host::EventWire::notice);
  auto notice = std::get<b::TaskNotice>(transfer::move(result).read);
  assert(std::get<b::TaskObservation>(notice.content).text == "ready");
  assert(notice.claim == "claim" && notice.id == "id" && notice.route.endpoint.empty());
  auto failed = [](b::TaskResponse response) { return std::get<b::TaskPoll>(response.read) == b::TaskPoll::failed; };
  assert(failed(host::read_event(packet, false, nullptr, host::EventWire::none)));
  wire_json::put(&packet, 3u, "endpoint");
  assert(failed(host::read_event(packet, false, nullptr, host::EventWire::notice)));
  wire_json::put(&packet, 4u, "chat");
  wire_json::put(&packet, 5u, "target");
  wire_json::put(&packet, 6u, "scope");
  auto routed = host::read_event(packet, false, nullptr, host::EventWire::notice);
  auto to = std::get<b::TaskNotice>(transfer::move(routed).read);
  assert(to.route.endpoint == "endpoint" && to.route.reply_target == "target" && to.route.scope == "scope");
  b::WorkflowReview grant{"other_workflow"};
  J source = {{"source_kind", "other_workflow"}, {"task_id", "t"}, {"workflow_id", "w"}, {"source_dependencies", J::object()}};
  wire_json::put(&packet, 2u, J::array({"other_workflow:42", "[]", source.dump()}));
  assert(failed(host::read_event(packet, false, nullptr, host::EventWire::workflow)));
  wire_json::put(&packet, 2u, J::array({"unknown", "other_workflow:42", "[]", source.dump()}));
  assert(failed(host::read_event(packet, false, nullptr, host::EventWire::workflow)));
  wire_json::put(&packet, 2u, J::array({"memory_proposal", "other_workflow:42", "[]", source.dump()}));
  assert(failed(host::read_event(packet, false, nullptr, host::EventWire::notice)));
  auto proposed = host::read_event(packet, false, nullptr, host::EventWire::workflow);
  auto routed_proposal = std::get<b::TaskNotice>(transfer::move(proposed).read);
  auto proposal = std::get<b::TaskProposal>(transfer::move(routed_proposal).content);
  assert(proposal.source == source.dump() && grant.admits(proposal.batch, &source));
  assert(!grant.admits("other_workflow:", &source) && !grant.admits("other_workflow_extra:42", &source));
  assert(!b::WorkflowReview{}.owns(&source));
  assert(!b::WorkflowReview{"other"}.owns(&source));
  source.erase("task_id");
  assert(!grant.admits(proposal.batch, &source));
  wire_json::put(&packet, 2u, J::array({"memory_proposal", "", "[]", "{}"}));
  assert(failed(host::read_event(packet, false, nullptr, host::EventWire::workflow)));
  host::Origins origins;
  origins.values.emplace(32, to.route);
  auto data = J::array({"claim", "id", "body", "32", "untrusted", "untrusted", "untrusted"});
  auto reply = host::read_event(data, false, &origins);
  auto old = std::get<b::TaskNotice>(transfer::move(reply).read);
  assert(old.route == to.route && std::get<std::string>(std::get<b::TaskContent>(old.content)) == "body");
  J release = {{"released_origins", J::array({32u})}};
  origins.release(&release);
  assert(failed(host::read_event(data, false, &origins)));
}
void device_completion() {
  namespace host = pal::native_v1::bootstrap::sidecar_host;
  host::DevicePost rejected = [](host::DeviceCall, host::DeviceDone) { return false; };
  assert(!host::lifecycle_request(&rejected, {"test", 1}));
  host::DevicePost decline = [](host::DeviceCall, host::DeviceDone reply) {
    reply(host::Declined{api::Receipt{7, 5, false, "busy"}});
    return true;
  };
  auto refused = host::lifecycle_exchange(&decline, {"test", 1});
  assert(std::get<host::Declined>(refused).receipt.body == "busy");
  host::DevicePost lost = [](host::DeviceCall, host::DeviceDone reply) {
    reply(Trouble{UV_ETIMEDOUT, wire::errc::transport_failed, true});
    return true;
  };
  auto unconfirmed = host::lifecycle_exchange(&lost, {"test", 1});
  assert(std::get<Trouble>(unconfirmed).submitted);
  host::DevicePost immediate = [](host::DeviceCall, host::DeviceDone reply) {
    reply(std::string("first"));
    reply(std::string("ignored"));
    return true;
  };
  assert(host::lifecycle_request(&immediate, {"test", 1}) == "first");
  for(unsigned i = 0; i < 16; ++i) {
    struct Delayed {
      host::DeviceDone done;
      void operator()() noexcept { done(std::string("delivered")); }
    };
    struct Completion {
      std::optional<fixture::Worker<Delayed>> worker;
      native::LoopCommands<Completion> commands{lease::access::make_rw(*this)};
      bool start(host::DeviceDone reply) {
        worker.emplace(Delayed{transfer::move(reply)});
        return true;
      }
      host::DevicePost submission() const {
        return [owner = commands.port()](host::DeviceCall, host::DeviceDone reply) { return owner->call<&Completion::start>(transfer::move(reply)); };
      }
    } completion;
    auto async = completion.submission();
    auto result = host::lifecycle_request(&async, {"test", 1});
    completion.worker->join();
    assert(result == "delivered");
  }
}
void scoped_model_selection() {
  namespace host = pal::native_v1::bootstrap::sidecar_host;
  using host::Json;
  std::error_code ec;
  auto path = std::filesystem::temp_directory_path(ec);
  assert(!ec);
  auto root = (path / "pal-sidecar-models-XXXXXX").string();
  assert(::mkdtemp(root.data()));
  auto file = root + "/pal.sqlite3";
  sqlite3* db{};
  assert(sqlite3_open(file.c_str(), &db) == SQLITE_OK);
  assert(sqlite3_exec(db,
                      "CREATE TABLE llm_endpoints (endpoint_id,provider,model_id,display_name,wire_shape,transport,base_url,auth_kind,credential_ref,"
                      "context_window,max_output_tokens,thinking_levels_blob,default_thinking_level,supports_tools,supports_streaming,"
                      "supports_vision,input_modalities_blob,output_modalities_blob,priority,enabled,capabilities_blob);"
                      "INSERT INTO llm_endpoints(endpoint_id,transport,auth_kind,credential_ref,enabled) VALUES"
                      " ('first','http','api_key_ref','TEST_FIRST',1), ('other','http','api_key_ref','TEST_OTHER',1);"
                      "CREATE TABLE pal_runtime_settings (setting_key,setting_value);"
                      "INSERT INTO pal_runtime_settings VALUES ('active_llm_endpoint_id','other'),('think_level:first','low'),('think_level:other','high');",
                      nullptr, nullptr, nullptr) == SQLITE_OK);
  assert(sqlite3_close(db) == SQLITE_OK);
  // A missing environment list is valid. The provider must still receive
  // exactly its own endpoint and the corresponding per-model settings.
  auto rows = host::model_rows(root, Json::parse(R"({"endpoints":["first"]})"));
  assert(rows && (*rows)["rows"].size() == 1 && (*rows)["rows"][0]["endpoint_id"] == "first");
  assert((*rows)["environment"] == Json::array());
  assert((*rows)["settings"].size() == 1 && (*rows)["settings"]["think_level:first"] == "low");
  auto allowed = host::model_rows(root, Json::parse(R"({"endpoints":["first"],"environment":["TEST_FIRST"]})"));
  assert(allowed && (*allowed)["environment"] == Json::array({"TEST_FIRST"}));
  assert(!host::model_rows(root, Json::parse(R"({"endpoints":["first"],"environment":["TEST_OTHER"]})")));
  assert(!host::model_rows(root, Json::parse(R"({"endpoints":["first","first"]})")));
  assert(::unlink(file.c_str()) == 0);
  assert(::rmdir(root.c_str()) == 0);
}
int main(int argc, char** argv) {
  scoped_model_selection();
  device_declarations();
  event_ownership();
  device_completion();
  assert(argc == 4 || argc == 5);
  assert(std::get<launch::Failure>(launch::configure({{"residency", "on_demand"}}, true)) == launch::Failure::continuous_service);
  assert(std::get<launch::Failure>(launch::configure({{"idle_timeout_seconds", -1}}, false)) == launch::Failure::invalid_policy);
  assert(std::get<launch::Failure>(launch::configure({{"sandbox", "auto"}}, false)) == launch::Failure::invalid_policy);
  auto digest = "pal/demo@sha256:" + std::string(64, 'a');
  auto mac = std::get<launch::Policy>(launch::configure({{"sandbox", "platform"}, {"docker_image", digest}}, false, true));
  assert(mac.docker_image == digest);
  assert(std::holds_alternative<launch::Failure>(launch::configure({{"sandbox", "platform"}}, false, true)));
  assert(std::holds_alternative<launch::Failure>(launch::configure({{"sandbox", "off"}, {"docker_image", digest}}, false, true)));
  assert(std::holds_alternative<launch::Failure>(launch::configure({{"sandbox", "platform"}, {"docker_image", "pal:latest"}}, false, true)));
  assert(std::holds_alternative<launch::Failure>(launch::configure({{"sandbox", "platform"}, {"docker_image", digest}}, false, false)));
  launch::Grants grants;
  grants.interpreter.assign(std::filesystem::absolute(argv[1]).string());
  grants.relay.assign(std::filesystem::canonical(argv[3]).string());
  grants.mounts.assign({{grants.relay, "/pal/plugin"}});
  auto host = std::get<child::Launch>(launch::docker({"/pal/plugin/sidecar", {}, {}, 8, true, 9}, mac, grants));
  assert(host.image == grants.interpreter && host.private_fd == 8 && host.peer_fd == 9 && host.environment.empty());
  auto spec = nlohmann::json::parse(host.arguments.back(), nullptr, false);
  assert(spec["image"] == digest && spec["network"] == false && spec["command"][0] == "/pal/plugin/sidecar");
  DeadlineTest{}.run();
  pressure();
  reject_bad_correlation(true);
  reject_bad_correlation(false);
  bool benchmark = argc == 5 && std::string_view(argv[4]) == "--benchmark";
  Fixture{}.run(argv[1], argv[2], argv[3], argc == 5 && !benchmark, benchmark);
}
