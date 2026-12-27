#include "../../../src/bootstrap/cache_notice_lifetime.hpp"
#include <cstdlib>
#include <cstdio>
#include <atomic>
#include <chrono>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Cache notice lifetime must compile without exceptions
#endif
namespace b = pal::native_v1::bootstrap::cache_notice;
namespace p = pal::native_v1;
namespace m = p::model;
using S = b::Machine::State;
using C = b::Code;
#define REQUIRE(expr)                                                                              \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "failed: %s\n", #expr);                                           \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
static m::reminder::DeadlinePlan plan() {
    return {{3, "resident", "binding", "epoch", "endpoint"},
            30.,
            60.,
            50000,
            m::cache_configuration::Mode::reminder};
}
static b::Observation fresh() {
    auto value = plan();
    return {std::move(value.key), value.mode, value.expires_at};
}
static b::Identity id() {
    return {"actor", "notice-1"};
}
static std::unique_ptr<b::Lifetime> acquire() {
    auto result = b::Lifetime::admit(id(), plan(), {10, 11}, 20.);
    return std::get<std::unique_ptr<b::Lifetime>>(std::move(result));
}
#ifdef PAL_NATIVE_NOTICE_KERNEL_TIMER_TEST
struct NoEffects final : p::EffectPort {
    p::Enqueue submit(p::Effect) noexcept override {
        return p::Enqueue::closed;
    }
    void cancel_generation(p::Ticket) noexcept override {}
};
struct Trace final : p::Observer {
    void observe(p::Trace) noexcept override {}
};
struct TimerService final : p::LoopService {
    std::unique_ptr<b::Lifetime> notice;
    std::optional<b::Observation> observed;
    std::atomic<bool> due_seen{false}, joined_seen{false};
    static double now() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    bool attach(uv_loop_s*) noexcept override {
        auto current = now();
        auto value = plan();
        value.notice_at = current;
        value.expires_at = current + 30.;
        observed.emplace(b::Observation{value.key, value.mode, value.expires_at});
        notice = std::get<std::unique_ptr<b::Lifetime>>(
            b::Lifetime::admit(id(), std::move(value), {2, 1}, current));
        return bool(notice);
    }
    p::ReceiptDelivery due(p::TimerReceipt receipt) noexcept {
        REQUIRE(receipt.disposition == p::TimerDisposition::due);
        auto current = now();
        REQUIRE(notice->timer(receipt, current) == C::ok && notice->state() == S::Due);
        REQUIRE(notice->deliver(10, std::move(*observed), current) == C::ok);
        due_seen.store(true, std::memory_order_release);
        return p::ReceiptDelivery::delivered;
    }
    p::ReceiptDelivery cancel(p::TimerReceipt receipt) noexcept {
        REQUIRE(receipt.disposition == p::TimerDisposition::cancelled);
        auto current = now();
        REQUIRE(notice->timer(receipt, current) == C::ok && notice->state() == S::RetiringDelivery);
        // Synthetic physical receipt; actual FF cancellation has already joined.
        REQUIRE(notice->settle_delivery(10, b::Delivery::delivered, current) == C::ok);
        REQUIRE(notice->withdraw(11) == C::ok);
        REQUIRE(notice->settle_withdrawal(11, true) == C::ok && notice->joined());
        joined_seen.store(true, std::memory_order_release);
        return p::ReceiptDelivery::delivered;
    }
    void shutdown() noexcept override {
        REQUIRE(notice && notice->joined());
        notice.reset();
    }
};
static void real_timer_lifetime() {
    NoEffects effects;
    Trace trace;
    TimerService service;
    auto resident = std::get<std::unique_ptr<p::Resident>>(p::Resident::create(
        {2, 16, 1}, {effects.bind_effects(), trace.bind_observer(), {}, service.bind_service()}));
    REQUIRE(resident->schedule_timer(
                {1, 30000, p::ReceiptSink<p::TimerReceipt>{[&](p::TimerReceipt receipt) noexcept {
                     return service.cancel(receipt);
                 }}}) == p::Enqueue::queued);
    REQUIRE(resident->schedule_timer(
                {2, 0, p::ReceiptSink<p::TimerReceipt>{[&](p::TimerReceipt receipt) noexcept {
                     return service.due(receipt);
                 }}}) == p::Enqueue::queued);
    auto wait = [](std::atomic<bool> const& flag) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!flag.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        REQUIRE(flag.load(std::memory_order_acquire));
    };
    wait(service.due_seen);
    REQUIRE(resident->cancel_timer(1));
    wait(service.joined_seen);
    REQUIRE(resident->stop_and_join().clean && !service.notice);
}
#endif
int main() {
#ifdef PAL_NATIVE_NOTICE_KERNEL_TIMER_TEST
    real_timer_lifetime();
#endif
    constexpr auto due = p::TimerDisposition::due;
    constexpr auto cancelled = p::TimerDisposition::cancelled;
    REQUIRE(std::get<C>(b::Lifetime::admit(id(), plan(), {10, 10}, 20.)) == C::invalid);
    REQUIRE(std::get<C>(b::Lifetime::admit(id(), plan(), {10, 11}, 60.)) == C::invalid);
    { // ordinary: busy retry, exact delivery, visible, one human claim, join.
        auto notice = acquire();
        REQUIRE(notice->timer({12, due}, 30.) == C::stale);
        REQUIRE(notice->timer({10, due}, 30.) == C::ok && notice->state() == S::Due);
        REQUIRE(!notice->pending_timers()->notice && notice->pending_timers()->expiry == 11);
        REQUIRE(notice->retry(10, 35., 30.) == C::invalid);
        REQUIRE(notice->retry(12, 36., 30.) == C::invalid);
        REQUIRE(notice->retry(12, 35., 30.) == C::ok && notice->state() == S::Armed);
        REQUIRE(notice->timer({10, due}, 35.) == C::stale);
        REQUIRE(notice->timer({12, due}, 35.) == C::ok && notice->state() == S::Due);
        REQUIRE(notice->deliver(20, fresh(), 35.) == C::ok && notice->state() == S::Delivering);
        REQUIRE(notice->settle_delivery(19, b::Delivery::delivered, 36.) == C::stale);
        REQUIRE(notice->settle_delivery(20, b::Delivery::delivered, 36.) == C::ok &&
                notice->state() == S::Visible);
        REQUIRE(std::get<C>(notice->claim({"alien", "notice-1"}, b::Action::compact, 36.)) ==
                C::stale);
        REQUIRE(std::get<C>(notice->claim({"actor", "wrong"}, b::Action::dismiss, 36.)) ==
                C::stale);
        auto selected = std::get<b::Claim>(notice->claim(id(), b::Action::compact, 36.));
        REQUIRE(selected.key.epoch == "epoch" && notice->state() == S::WithdrawalNeeded);
        REQUIRE(std::get<C>(notice->claim(id(), b::Action::compact, 36.)) == C::wrong_phase);
        REQUIRE(notice->withdraw(20) == C::invalid);
        REQUIRE(notice->withdraw(21) == C::ok && notice->state() == S::Withdrawing);
        REQUIRE(notice->settle_withdrawal(20, true) == C::stale);
        REQUIRE(notice->settle_withdrawal(21, true) == C::ok && !notice->joined());
        REQUIRE(notice->timer({11, cancelled}, 36.) == C::ok && notice->joined() &&
                notice->withdrawal_unconfirmed() == false);
    }
    { // expiry/cancel before notification joins both timer receipts.
        auto notice = acquire();
        REQUIRE(notice->retire() == C::ok && notice->state() == S::Closed && !notice->joined());
        REQUIRE(notice->timer({10, due}, 31.) == C::ok);
        REQUIRE(notice->timer({10, cancelled}, 31.) == C::stale);
        REQUIRE(notice->timer({11, cancelled}, 31.) == C::ok && notice->joined());
    }
    { // delivery after expiry requires withdrawal, never reopens a claim.
        auto notice = acquire();
        REQUIRE(notice->timer({10, due}, 30.) == C::ok);
        REQUIRE(notice->deliver(20, fresh(), 30.) == C::ok);
        REQUIRE(notice->timer({11, due}, 60.) == C::ok && notice->state() == S::RetiringDelivery &&
                !notice->joined());
        REQUIRE(notice->settle_delivery(20, b::Delivery::delivered, 61.) == C::ok &&
                notice->state() == S::WithdrawalNeeded);
        REQUIRE(std::get<C>(notice->claim(id(), b::Action::dismiss, 61.)) == C::wrong_phase);
        REQUIRE(notice->withdraw(21) == C::ok);
        REQUIRE(notice->settle_withdrawal(21, false) == C::ok && notice->joined() &&
                notice->withdrawal_unconfirmed() == true);
    }
    { // exact absence versus uncertain physical publication.
        auto notice = acquire();
        REQUIRE(notice->timer({10, due}, 30.) == C::ok);
        REQUIRE(notice->deliver(20, fresh(), 30.) == C::ok);
        REQUIRE(notice->settle_delivery(20, b::Delivery::uncertain, 31.) == C::ok &&
                notice->state() == S::WithdrawalNeeded);
        REQUIRE(notice->withdraw(21) == C::ok);
        REQUIRE(notice->timer({11, cancelled}, 31.) == C::ok && !notice->joined());
        REQUIRE(notice->settle_withdrawal(21, true) == C::ok && notice->joined());
        notice = acquire();
        REQUIRE(notice->timer({10, due}, 30.) == C::ok);
        REQUIRE(notice->deliver(20, fresh(), 30.) == C::ok);
        REQUIRE(notice->retire() == C::ok);
        REQUIRE(notice->settle_delivery(20, b::Delivery::absent, 31.) == C::ok &&
                notice->state() == S::Closed);
        REQUIRE(notice->timer({11, cancelled}, 31.) == C::ok && notice->joined());
    }
    { // stale cache generation, expired fresh record, invalid early timer.
        auto notice = acquire();
        REQUIRE(notice->timer({10, due}, 30.) == C::ok);
        auto replaced = fresh();
        replaced.key.catalogue = 4;
        REQUIRE(notice->deliver(20, std::move(replaced), 30.) == C::stale &&
                notice->state() == S::Closed);
        REQUIRE(notice->timer({11, cancelled}, 30.) == C::ok && notice->joined());
        notice = acquire();
        REQUIRE(notice->timer({10, due}, 30.) == C::ok);
        auto expired = fresh();
        expired.expires_at = 30.;
        REQUIRE(notice->deliver(20, std::move(expired), 30.) == C::expired &&
                notice->state() == S::Closed);
        REQUIRE(notice->timer({11, cancelled}, 30.) == C::ok && notice->joined());
        notice = acquire();
        REQUIRE(notice->timer({10, due}, 29.) == C::invalid && notice->state() == S::Closed);
        REQUIRE(notice->timer({11, cancelled}, 29.) == C::ok && notice->joined());
    }
    { // foreign owner cannot mutate or join any receipt.
        auto notice = acquire();
        bool refused = false;
        std::thread foreign([&] {
            refused = notice->retire() == C::wrong_owner &&
                      notice->timer({10, due}, 30.) == C::wrong_owner && !notice->joined() &&
                      !notice->state() && !notice->pending_timers() &&
                      !notice->withdrawal_unconfirmed();
        });
        foreign.join();
        REQUIRE(refused);
        REQUIRE(notice->timer({11, due}, 60.) == C::ok);
        REQUIRE(notice->timer({10, cancelled}, 60.) == C::ok && notice->joined());
    }
}
