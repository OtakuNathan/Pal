#pragma once
#include "pal_native/cache_deadline_values.hpp"
#include "pal_native/resident.hpp"
#include <algorithm>
#include <cmath>
#include <memory>
#include <new>
#include <optional>
#include <thread>
#include <utility>
#include <variant>
#define SM_DEF "cache_notice_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap::cache_notice {
struct Machine final : jacquard::CacheNoticePhase::Machine<Machine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Machine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Machine::validate_rulebook());
enum class Code { ok, invalid, wrong_owner, stale, wrong_phase, expired, unavailable };
enum class Delivery { delivered, absent, uncertain };
enum class Action { dismiss, disable, compact };
struct Identity {
    std::string scope, notice;
    bool operator==(Identity const&) const = default;
};
struct Offers {
    std::uint64_t notice, expiry;
};
struct PendingTimers {
    std::optional<std::uint64_t> notice, expiry;
};
struct Observation {
    model::reminder::DeadlineKey key;
    model::cache_configuration::Mode mode;
    double expires_at; // from the fresh, admitted observation
};
struct Claim {
    Identity identity;
    model::reminder::DeadlineKey key;
    Action action; // human request only; domain compaction still separately admitted
};
using ClaimResult = std::variant<Claim, Code>;
// One notice generation. Actual timer and physical delivery IDs cannot
// disappear on retirement; all accepted receipts must still join. The
// transport retains exact reply authority and receives only a typed
// fixed cache notice, not arbitrary business dispatch.
class Lifetime final {
    using S = Machine::State;
    using E = Machine::Event;
    Machine phase_;
    const std::thread::id owner_;
    Identity identity_;
    model::reminder::DeadlinePlan plan_;
    PendingTimers timers_;
    std::uint64_t last_timer_;
    std::uint64_t delivery_ = 0, withdrawal_ = 0, last_physical_ = 0;
    double armed_at_;
    bool withdrawal_unconfirmed_ = false;
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }
    static bool time(double now) noexcept {
        return std::isfinite(now) && now >= 0.;
    }
    bool live(double now) const noexcept {
        return time(now) && now < plan_.expires_at;
    }
    bool retired() const noexcept {
        auto state = phase_.state();
        return state == S::RetiringDelivery || state == S::WithdrawalNeeded ||
               state == S::Withdrawing || state == S::Closed;
    }
    template <E Event> void advance() noexcept {
        if (!phase_.dispatch<Event>())
            std::terminate();
    }
    Lifetime(Identity identity, model::reminder::DeadlinePlan plan, Offers timers)
        : owner_(std::this_thread::get_id()), identity_(std::move(identity)),
          plan_(std::move(plan)), timers_{timers.notice, timers.expiry},
          last_timer_(std::max(timers.notice, timers.expiry)), armed_at_(plan_.notice_at) {}

  public:
    Lifetime(Lifetime const&) = delete;
    Lifetime& operator=(Lifetime const&) = delete;
    Lifetime(Lifetime&&) = delete;
    Lifetime& operator=(Lifetime&&) = delete;
    using Admission = std::variant<std::unique_ptr<Lifetime>, Code>;
    static Admission admit(Identity identity, model::reminder::DeadlinePlan plan, Offers timers,
                           double now) {
        if (identity.scope.empty() || identity.notice.empty() || !timers.notice || !timers.expiry ||
            timers.notice == timers.expiry || !plan.key.catalogue || plan.key.scope.empty() ||
            plan.key.binding.empty() || plan.key.epoch.empty() || plan.key.endpoint.empty() ||
            !time(now) || !time(plan.notice_at) || !time(plan.expires_at) ||
            plan.notice_at >= plan.expires_at || now >= plan.expires_at)
            return Code::invalid;
        auto value = std::unique_ptr<Lifetime>(
            new (std::nothrow) Lifetime(std::move(identity), std::move(plan), timers));
        if (!value)
            return Code::unavailable;
        return value;
    }
    [[nodiscard]] std::optional<S> state() const noexcept {
        return on_owner() ? std::optional<S>(phase_.state()) : std::nullopt;
    }
    [[nodiscard]] std::optional<PendingTimers> pending_timers() const noexcept {
        return on_owner() ? std::optional<PendingTimers>(timers_) : std::nullopt;
    }
    [[nodiscard]] bool joined() const noexcept {
        return on_owner() && state() == S::Closed && !timers_.notice && !timers_.expiry &&
               !delivery_ && !withdrawal_;
    }
    [[nodiscard]] std::optional<bool> withdrawal_unconfirmed() const noexcept {
        return on_owner() ? std::optional<bool>(withdrawal_unconfirmed_) : std::nullopt;
    }
    Code retire() noexcept {
        if (!on_owner())
            return Code::wrong_owner;
        if (!retired())
            advance<E::Retire>();
        return Code::ok;
    }
    // The caller cancels any other remaining timer after retirement; the
    // identities stay here until the dispatch owner delivers its receipt.
    Code timer(TimerReceipt receipt, double now) noexcept {
        if (!on_owner())
            return Code::wrong_owner;
        if (!time(now))
            return Code::invalid;
        if (timers_.expiry && receipt.identity == *timers_.expiry) {
            timers_.expiry.reset();
            (void)retire();
            if (receipt.disposition == TimerDisposition::due && now < plan_.expires_at)
                return Code::invalid;
            return Code::ok;
        }
        if (!timers_.notice || receipt.identity != *timers_.notice)
            return Code::stale;
        timers_.notice.reset();
        if (retired())
            return Code::ok;
        if (state() != S::Armed)
            return Code::wrong_phase;
        if (receipt.disposition != TimerDisposition::due || !live(now))
            return retire();
        if (now < armed_at_) {
            (void)retire();
            return Code::invalid;
        }
        advance<E::NoticeDue>();
        return Code::ok;
    }
    // A busy callback may be offered another exact timer, never beyond the
    // immutable expiry. An accepted timer identity is not reusable.
    Code retry(std::uint64_t timer, double due_at, double now) noexcept {
        if (!on_owner())
            return Code::wrong_owner;
        if (state() != S::Due || timers_.notice)
            return Code::wrong_phase;
        if (!live(now)) {
            (void)retire();
            return Code::expired;
        }
        if (timer <= last_timer_ || !time(due_at) || due_at < now || due_at >= plan_.expires_at ||
            due_at - now > 5.)
            return Code::invalid;
        timers_.notice = last_timer_ = timer;
        armed_at_ = due_at;
        advance<E::Retry>();
        return Code::ok;
    }
    Code deliver(std::uint64_t ticket, Observation fresh, double now) noexcept {
        if (!on_owner())
            return Code::wrong_owner;
        if (state() != S::Due)
            return Code::wrong_phase;
        if (!live(now) || !time(fresh.expires_at) || now >= fresh.expires_at) {
            (void)retire();
            return Code::expired;
        }
        if (fresh.key != plan_.key || fresh.mode != plan_.mode) {
            (void)retire();
            return Code::stale;
        }
        if (ticket <= last_physical_)
            return Code::invalid;
        delivery_ = last_physical_ = ticket;
        advance<E::Deliver>();
        return Code::ok;
    }
    Code settle_delivery(std::uint64_t ticket, Delivery result, double now) noexcept {
        if (!on_owner())
            return Code::wrong_owner;
        if (!ticket || delivery_ != ticket)
            return Code::stale;
        if (!time(now))
            return Code::invalid;
        if (state() != S::Delivering && state() != S::RetiringDelivery)
            return Code::wrong_phase;
        if (!live(now))
            (void)retire();
        switch (result) {
        case Delivery::delivered:
            advance<E::Delivered>();
            break;
        case Delivery::absent:
            advance<E::DeliveryAbsent>();
            break;
        case Delivery::uncertain:
            advance<E::DeliveryUncertain>();
            break;
        default:
            return Code::invalid;
        }
        delivery_ = 0;
        return Code::ok;
    }
    ClaimResult claim(Identity identity, Action action, double now) {
        if (!on_owner())
            return Code::wrong_owner;
        if (state() != S::Visible)
            return Code::wrong_phase;
        if (!live(now)) {
            (void)retire();
            return Code::expired;
        }
        if (identity != identity_)
            return Code::stale;
        if (action != Action::dismiss && action != Action::disable && action != Action::compact)
            return Code::invalid;
        advance<E::Claim>();
        return Claim{std::move(identity), plan_.key, action};
    }
    Code withdraw(std::uint64_t ticket) noexcept {
        if (!on_owner())
            return Code::wrong_owner;
        if (state() != S::WithdrawalNeeded)
            return Code::wrong_phase;
        if (ticket <= last_physical_)
            return Code::invalid;
        withdrawal_ = last_physical_ = ticket;
        advance<E::Withdraw>();
        return Code::ok;
    }
    Code settle_withdrawal(std::uint64_t ticket, bool confirmed) noexcept {
        if (!on_owner())
            return Code::wrong_owner;
        if (!ticket || withdrawal_ != ticket)
            return Code::stale;
        if (state() != S::Withdrawing)
            return Code::wrong_phase;
        if (confirmed)
            advance<E::Withdrawn>();
        else {
            withdrawal_unconfirmed_ = true;
            advance<E::WithdrawalUnconfirmed>();
        }
        withdrawal_ = 0;
        return Code::ok;
    }
};
}
