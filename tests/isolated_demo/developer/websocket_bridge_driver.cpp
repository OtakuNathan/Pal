#include "websocket_bridge.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
using namespace pal::native_v1;
void check(bool b) {
    if (!b)
        std::abort();
}
struct Port final : EffectPort {
    Enqueue submit(Effect) noexcept override {
        return Enqueue::closed;
    }
    void cancel_generation(Ticket) noexcept override {}
};
struct TraceSink final : Observer {
    void observe(Trace) noexcept override {}
};
int main(int argc, char** argv) {
    check(argc == 3);
    auto mode = std::string_view(argv[2]);
    ws::Bridge bridge(mode == "bad_bridge" ? 0 : 2);
    Port port;
    TraceSink trace;
    auto created = Resident::create(
        {2, 8, 1}, {port.bind_effects(), trace.bind_observer(), {}, bridge.bind_service()});
    if (mode == "bad_bridge") {
        check(std::get<ResidentCreateFailure>(created).code == ResidentCreateCode::service_attach);
        check(!bridge.await_ready());
        std::cout << "passed\n";
        return 0;
    }
    check(std::holds_alternative<std::unique_ptr<Resident>>(created));
    auto& resident = *std::get<std::unique_ptr<Resident>>(created);
    check(bridge.await_ready());
    ws::Connect config;
    config.url = argv[1];
    config.proxy = http::ProxyPolicy::direct;
    auto id = bridge.stage(std::move(config));
    check(id.has_value());
    std::optional<ws::ConnectionId> staged;
    if (mode == "shutdown") {
        ws::Connect pending;
        pending.url = argv[1];
        staged = bridge.stage(std::move(pending));
        check(staged.has_value());
    }
    if (mode == "pre_cancel") {
        check(bridge.cancel(*id));
        check(std::holds_alternative<ws::Cancelled>(bridge.perform(*id, ws::Open{})));
    } else {
        check(std::holds_alternative<ws::Opened>(bridge.perform(*id, ws::Open{})));
        check(std::holds_alternative<ws::Sent>(
            bridge.perform(*id, ws::Send{{ws::MessageKind::text, "hello"}, 2000})));
        if (mode == "cancel" || mode == "shutdown" || mode == "close_waiter") {
            std::thread cancel([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (mode == "shutdown")
                    resident.request_stop();
                else if (mode == "close_waiter")
                    check(bridge.close(*id));
                else
                    check(bridge.cancel(*id));
            });
            check(std::holds_alternative<ws::Cancelled>(bridge.perform(*id, ws::Receive{3000})));
            cancel.join();
        } else {
            auto value = bridge.perform(*id, ws::Receive{2000});
            auto* message = std::get_if<ws::Message>(&value);
            check(message && message->kind == ws::MessageKind::text && message->bytes == "hello");
            auto available = bridge.perform(*id, ws::Probe{});
            check(std::get<ws::Available>(available).open);
        }
    }
    check(bridge.close(*id));
    if (mode == "close_waiter") {
        ws::Connect replacement;
        replacement.url = argv[1];
        auto next = bridge.stage(std::move(replacement));
        check(next && next->value != id->value);
        check(bridge.close(*next));
    }
    check(resident.stop_and_join().clean);
    if (staged) {
        check(std::holds_alternative<ws::Cancelled>(bridge.perform(*staged, ws::Open{})));
        check(bridge.cancel(*staged));
        std::thread first([&] { check(bridge.close(*staged)); });
        std::thread second([&] { check(bridge.close(*staged)); });
        first.join();
        second.join();
        check(!bridge.cancel(*staged));
        check(std::holds_alternative<ws::Failure>(bridge.perform(*staged, ws::Open{})));
    }
    std::cout << "passed\n";
}
