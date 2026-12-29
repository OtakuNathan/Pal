#include "http_bridge.hpp"
#include <array>
#include <cstdlib>
#include <iostream>
#include "fixture_worker.hpp"

using namespace pal::native_v1;
namespace h = pal::native_v1::http;
void check(bool b) {
    if (!b)
        std::abort();
}
struct Port final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, Port> effects_slot_{this};

  public:
    [[nodiscard]] auto bind_effects() {
        return effects_slot_.bind_effects();
    }
    Enqueue submit(Effect) noexcept {
        return Enqueue::closed;
    }
    void cancel_generation(Ticket) noexcept {}
};
struct TraceSink final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, TraceSink> observer_slot_{this};

  public:
    [[nodiscard]] auto bind_observer() {
        return observer_slot_.bind_observer();
    }
    void observe(Trace) noexcept {}
};
int main(int argc, char** argv) {
    check(argc == 3);
    h::Bridge bridge(2, 2);
    Port port;
    TraceSink trace;
    auto created = Resident::create(
        {2, 8, 1}, {port.bind_effects(), trace.bind_observer(), {}, bridge.bind_service()});
    check(std::holds_alternative<std::unique_ptr<Resident>>(created));
    auto* resident = std::get<std::unique_ptr<Resident>>(created).get();
    check(bridge.await_ready());
    auto pool = bridge.open_pool(h::ProxyPolicy::direct);
    check(pool.has_value());
    auto request = [argv] {
        return h::Request{"POST",
                          argv[1],
                          {{"X-Arbitrary", "one"}, {"X-Arbitrary", "two"}},
                          std::string("\0\xff\x80", 3)};
    };
    auto a = bridge.submit(*pool, request());
    check(std::holds_alternative<h::RequestId>(a));
    auto id = std::get<h::RequestId>(a);
    check(bridge.retire(*pool));
    check(std::holds_alternative<h::Failure>(bridge.submit(*pool, request())));
    auto mode = std::string_view(argv[2]);
    if (mode == "shutdown") {
        // A live lower receipt and a second never-submitted stage must both
        // settle when the owner stops. No new admission after wake closure.
        auto second_pool = bridge.open_pool(h::ProxyPolicy::direct);
        check(second_pool.has_value());
        auto staged = bridge.submit(*second_pool, request());
        check(std::holds_alternative<h::RequestId>(staged));
        std::optional<h::Observation> observed;
        fixture::Worker waiter(
            [out = &observed, owner = &bridge, id]() noexcept { out->emplace(owner->next(id)); });
        uv_sleep(100);
        check(resident->stop_and_join().clean);
        waiter.join();
        check(observed && std::holds_alternative<h::Cancelled>(*observed));
        const auto staged_id = std::get<h::RequestId>(staged);
        // Once the resident loop is gone only the immutable terminal handoff
        // survives. Concurrent readers must claim the same receipt exactly once.
        std::array<std::optional<h::Observation>, 2> terminal;
        fixture::Worker first([out = &terminal[0], owner = &bridge, staged_id]() noexcept {
            out->emplace(owner->next(staged_id));
        });
        fixture::Worker second([out = &terminal[1], owner = &bridge, staged_id]() noexcept {
            out->emplace(owner->next(staged_id));
        });
        first.join();
        second.join();
        check(terminal[0] && terminal[1]);
        check(std::holds_alternative<h::Cancelled>(*terminal[0]) !=
              std::holds_alternative<h::Cancelled>(*terminal[1]));
        check(std::holds_alternative<h::Failure>(*terminal[0]) !=
              std::holds_alternative<h::Failure>(*terminal[1]));
        check(bridge.close_request(staged_id));
        check(!bridge.open_pool());
    } else if (mode == "close_waiter") {
        std::optional<h::Observation> observed;
        fixture::Worker waiter(
            [out = &observed, owner = &bridge, id]() noexcept { out->emplace(owner->next(id)); });
        uv_sleep(100);
        check(bridge.close_request(id));
        waiter.join();
        check(observed && std::holds_alternative<h::Cancelled>(*observed));
        auto fresh = bridge.open_pool(h::ProxyPolicy::direct);
        check(fresh.has_value());
        auto second = bridge.submit(*fresh, request());
        check(std::holds_alternative<h::RequestId>(second));
        auto third = bridge.submit(*fresh, request());
        check(std::holds_alternative<h::RequestId>(third));
        check(std::holds_alternative<h::Failure>(bridge.submit(*fresh, request())));
        check(bridge.close_request(std::get<h::RequestId>(second)));
        check(bridge.close_request(std::get<h::RequestId>(third)));
    } else if (mode == "cancel_unread") {
        // After the caller takes a Head the bridge owns an active exchange
        // without a lower continuation. Cancel drains without any caller.
        check(std::holds_alternative<h::Head>(bridge.next(id)));
        check(bridge.cancel(id));
        check(std::holds_alternative<h::Cancelled>(bridge.next(id)));
    } else if (mode == "pre_cancel") {
        check(bridge.close_request(id));
    } else if (mode == "cancel") {
        fixture::Worker cancel([owner = &bridge, id]() noexcept {
            uv_sleep(100);
            check(owner->cancel(id));
        });
        check(std::holds_alternative<h::Cancelled>(bridge.next(id)));
        cancel.join();
    } else {
        auto head = bridge.next(id);
        check(std::holds_alternative<h::Head>(head));
        std::string bytes;
        for (;;) {
            auto o = bridge.next(id);
            if (std::holds_alternative<h::End>(o))
                break;
            check(std::holds_alternative<h::Chunk>(o));
            bytes += std::get<h::Chunk>(o).bytes;
        }
        check(bytes == std::string("\0\xff\x80", 3));
    }
    check(bridge.close_request(id));
    check(resident->stop_and_join().clean);
    std::cout << "passed\n";
}
