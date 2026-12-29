#include "plugin_child.hpp"
#include "plugin_transport.hpp"
#include <filesystem>
#include <cassert>
using namespace pal::native_v1::config::plugin_service;

namespace child = pal::native_v1::bootstrap::plugin_child;

namespace transport = pal::native_v1::bootstrap::plugin_transport;
namespace api = pal::native_v1::plugin_service;
namespace rpc = portal::typed_rpc;
using namespace transport;

int responder() {
    auto bound = api::bind_control({1, "demo", std::string(512 * 1024, 'x')}, [] { return false; });
    auto router = std::get<rpc::router>(std::move(bound));
    for (int i = 0; i < 3; ++i) {
        Bytes frame(rpc::header_size);
        if (::recv(3, frame.data(), frame.size(), MSG_WAITALL) !=
            static_cast<ssize_t>(frame.size()))
            return 2;
        auto size = wire::detail::little_endian_io<std::uint32_t>::load(frame.data() + 20);
        if (size > 64)
            return 3;
        frame.resize(rpc::header_size + size);
        if (size && ::recv(3, frame.data() + rpc::header_size, size, MSG_WAITALL) != size)
            return 4;
        if (i == 2)
            return 0;
        Bytes reply;
        if (router.dispatch_into(frame, reply, limits) != wire::errc::ok)
            return 5;
        for (std::size_t offset = 0; offset < reply.size();) {
            auto n = ::write(3, reply.data() + offset,
                             std::min<std::size_t>(4093, reply.size() - offset));
            if (n <= 0)
                return 6;
            offset += n;
        }
    }
    return 7;
}
void round_trip(std::string executable) {
    uv_loop_t loop{};
    assert(!uv_loop_init(&loop));
    child::Child owner;
    Channel port;
    auto pair = std::get<Pair>(open_pair());
    assert(port.bind(&loop, std::move(pair.host)) == 0);
    auto step = owner.launch();
    bool lost = false, joined = false;
    assert(!owner.spawn(
        &loop, step, {std::move(executable), {"serve"}, {}, *pair.child}, [&](child::Exit exit) {
            assert(exit.status == 0 && !exit.signal);
            assert(owner.exited(exit.generation, uv_now(&loop)).action == Action::delay);
            assert(owner.stop(exit.generation).action == Action::detached);
            joined = true;
        }));
    pair.child.reset();
    Bytes describe, probe;
    assert(rpc::encode_request<api::Describe>(describe, limits) == wire::errc::ok);
    assert(rpc::encode_request<api::ProbeIdle>(probe, limits, Number{1}) == wire::errc::ok);
    assert(port.send(
               describe, 10000, Done{[&](Reply reply) {
                   auto description = rpc::decode_response<api::Describe>(
                       wire::view(std::get<Bytes>(reply)), limits);
                   assert(description && description.value.direct == std::string(512 * 1024, 'x'));
                   assert(owner.authenticate(description.value.attachment, uv_now(&loop)).action ==
                          Action::available);
                   assert(!port.send(
                       probe, 10000, Done{[&](Reply answer) {
                           auto idle = rpc::decode_response<api::ProbeIdle>(
                               wire::view(std::get<Bytes>(answer)), limits);
                           assert(idle && !idle.value.busy && idle.value.attachment == 1 &&
                                  idle.value.ticket == 1);
                           assert(!port.send(probe, 10000, Done{[&](Reply missing) {
                                                 auto error = std::get<Trouble>(missing);
                                                 assert(error.submitted && error.system == UV_EOF);
                                                 assert(port.send(probe, 1000, Done{[](Reply) {
                                                                      assert(false);
                                                                  }}) == UV_ENOTCONN);
                                                 port.close();
                                                 lost = true;
                                             }}));
                       }}));
               }}) == 0);
    assert(port.send(describe, 10000, Done{[](Reply) { assert(false); }}) == UV_EBUSY);
    assert(!uv_run(&loop, UV_RUN_DEFAULT));
    assert(lost && joined);
    auto silent = std::get<Pair>(open_pair());
    assert(!port.bind(&loop, std::move(silent.host)));
    bool timed = false;
    assert(!port.send(describe, 50, Done{[&](Reply timeout) {
                          assert(std::get<Trouble>(timeout).system == UV_ETIMEDOUT);
                          timed = true;
                          port.close();
                      }}));
    assert(!uv_run(&loop, UV_RUN_DEFAULT));
    assert(timed);
    auto pending = std::get<Pair>(open_pair());
    assert(!port.bind(&loop, std::move(pending.host)));
    bool cancelled = false;
    assert(!port.send(describe, 5000, Done{[&](Reply reply) {
                          auto error = std::get<Trouble>(reply);
                          assert(error.system == UV_ECANCELED && !error.submitted);
                          cancelled = true;
                      }}));
    port.close();
    assert(cancelled);
    assert(!uv_run(&loop, UV_RUN_DEFAULT));
    assert(!uv_loop_close(&loop));
}

void reaping() {
    uv_loop_t loop{};
    assert(uv_loop_init(&loop) == 0);
    child::Child owner;
    auto first = owner.launch();
    assert(owner.authenticate(first.generation, 0).code == Code::illegal);
    assert(owner.spawn(&loop, first, {"/bin/false", {}, {}}, [&](child::Exit end) {
        assert(end.signal == 0 && end.status != 0 && end.generation == 1);
        auto wait = owner.exited(end.generation, uv_now(&loop));
        assert(wait.action == Action::delay);
        assert(owner.delay(&loop, wait, [&](Number id) {
            auto retry = owner.retry(id, uv_now(&loop));
            assert(retry.action == Action::spawn && retry.generation == 2);
            assert(owner.spawn(&loop, retry, {"/bin/sleep", {"60"}, {}}, [&](child::Exit exit) {
                assert(exit.generation == 2 && exit.signal == SIGTERM);
                assert(owner.exited(exit.generation, uv_now(&loop)).action == Action::detached);
            }) == 0);
            assert(owner.authenticate(1, uv_now(&loop)).code == Code::stale);
            assert(owner.authenticate(2, uv_now(&loop)).action == Action::available);
            assert(owner.admits(2));
            assert(owner.stop(2).action == Action::terminate);
            assert(!owner.admits(2) && owner.terminate(1) == UV_EINVAL);
            assert(owner.terminate(2) == 0);
        }) == 0);
    }) == 0);
    assert(!uv_run(&loop, UV_RUN_DEFAULT));
    assert(owner.state() == S::Dormant && owner.generation() == 2);
    auto missing = owner.launch();
    assert(owner.spawn(&loop, missing, {"/nonexistent/pal-fixture", {}, {}},
                       [](child::Exit) { assert(false); }) == UV_ENOENT);
    auto waiting = owner.exited(missing.generation, uv_now(&loop));
    assert(owner.delay(&loop, waiting, [](Number) { assert(false); }) == 0);
    assert(owner.stop(missing.generation).action == Action::detached);
    assert(!uv_run(&loop, UV_RUN_DEFAULT));
    assert(!uv_loop_close(&loop));
}
int main(int argc, char** argv) {
    if (argc == 2)
        return responder();
    round_trip(std::filesystem::absolute(argv[0]).string());
    reaping();
    Lifetime child;
    assert(child.launch().generation == 1);
    assert(!child.admits(1));
    assert(child.authenticated(1, 0).action == Action::available);
    assert(child.admits(1));
    Number now = 1;
    for (auto expected : {1000U, 5000U, 30000U}) {
        auto id = child.generation();
        auto wait = child.exited(id, now);
        assert(wait.action == Action::delay && wait.delay_ms == expected && !child.admits(id));
        assert(child.exited(id, now).code == Code::illegal);
        assert(child.retry(id, now + expected - 1).code == Code::early);
        now += expected;
        assert(child.retry(id, now).action == Action::spawn);
        assert(child.retry(id, now).code == Code::stale);
        assert(child.authenticated(id, now).code == Code::stale);
        assert(child.stop(id).code == Code::stale);
        assert(!child.admits(id + 1));
    }
    assert(child.exited(4, now).action == Action::unavailable);
    assert(child.launch().code == Code::illegal);
    assert(child.stop(4).action == Action::detached);
    assert(child.launch().generation == 5);
    assert(child.exited(5, now).delay_ms == 1000);
    now += 1000;
    assert(child.retry(5, now).generation == 6);
    assert(child.authenticated(6, now).action == Action::available);
    now += 299999;
    assert(child.exited(6, now).delay_ms == 5000);
    now += 5000;
    assert(child.retry(6, now).generation == 7);
    assert(child.authenticated(7, now).action == Action::available);
    now += 300000;
    assert(child.exited(7, now).delay_ms == 1000);
    assert(child.stop(7).action == Action::detached);
    assert(child.retry(7, now + 30000).code == Code::illegal);
    assert(child.launch().generation == 8);
    assert(child.stop(8).action == Action::terminate);
    assert(child.authenticated(8, now).code == Code::illegal);
    assert(child.exited(8, now).action == Action::detached);
    assert(child.launch().generation == 9);
    assert(child.exited(9, now).action == Action::delay);
    assert(child.timer_error(8).code == Code::stale);
    assert(child.timer_error(9).action == Action::unavailable);
    assert(child.stop(9).action == Action::detached);
}
