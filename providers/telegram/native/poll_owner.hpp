#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#define SM_DEF "telegram_poll.inc"
#include <jacquard/machine.hpp>

namespace tg {
using Clock = std::chrono::steady_clock;
struct Phase final : jacquard::TelegramPoll::Machine<Phase> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Phase::validate_rulebook());

class Poll {
    using E = Phase::Event;
    using S = Phase::State;
    Phase phase;
    Clock::time_point due{};
    unsigned failures{};
    std::uint64_t offset_{}, candidate{};
    bool pending{};

  public:
    auto offset() const noexcept {
        return offset_;
    }
    bool ready(Clock::time_point now) noexcept {
        if (now < due)
            return false;
        if (phase.state() == S::Backoff)
            return phase.dispatch<E::Wake>();
        return phase.state() == S::Ready;
    }
    bool pause(bool requested) noexcept {
        if (requested == paused())
            return true;
        return requested ? phase.dispatch<E::Pause>() : phase.dispatch<E::Resume>();
    }
    bool paused() const noexcept {
        return phase.state() == S::Paused;
    }
    bool fetch() noexcept {
        return phase.dispatch<E::Fetch>();
    }
    bool failed(Clock::time_point now, unsigned retry_after) noexcept {
        if (!phase.dispatch<E::Failure>())
            return false;
        auto seconds = std::max(retry_after, std::min(30U, 1U << failures));
        failures = std::min(failures + 1, 5U);
        due = now + std::chrono::seconds(seconds);
        return true;
    }
    bool received(std::uint64_t next) noexcept {
        if (next && next <= offset_)
            return false;
        if (!(next ? phase.dispatch<E::Batch>() : phase.dispatch<E::Empty>()))
            return false;
        failures = 0;
        pending = false;
        candidate = next;
        return true;
    }
    bool enqueued() noexcept {
        if (!phase.dispatch<E::Enqueued>())
            return false;
        offset_ = candidate;
        pending = true;
        return true;
    }
    bool resolve() noexcept {
        return phase.dispatch<E::Resolve>();
    }
    bool located() noexcept {
        return phase.dispatch<E::Located>();
    }
    bool downloaded() noexcept {
        return phase.dispatch<E::Downloaded>();
    }
    bool rejected() noexcept {
        return phase.dispatch<E::Rejected>();
    }
    bool borrow() noexcept {
        return phase.dispatch<E::Borrow>();
    }
    bool granted() noexcept {
        return phase.dispatch<E::Granted>();
    }
    bool imported() noexcept {
        return phase.dispatch<E::Imported>();
    }
    bool published() noexcept {
        return phase.dispatch<E::Published>();
    }
    bool settle(bool ok) noexcept {
        return ok ? phase.dispatch<E::Settled>() : phase.dispatch<E::Unsettled>();
    }
    bool acquiring() const noexcept {
        return phase.state() == S::Acquiring;
    }
    bool importing() const noexcept {
        return phase.state() == S::Importing;
    }
    bool publishing() const noexcept {
        return phase.state() == S::Publishing;
    }
    bool settling() const noexcept {
        return phase.state() == S::Settling;
    }
    bool artifact() const noexcept {
        return acquiring() || importing() || publishing() || settling();
    }
    bool lookup() const noexcept {
        return phase.state() == S::Lookup;
    }
    bool media() const noexcept {
        return lookup() || phase.state() == S::Download;
    }
    bool offering() const noexcept {
        return phase.state() == S::Offering;
    }
    bool needs_confirmation() const noexcept {
        return pending;
    }
    bool stop() noexcept {
        return pending ? phase.dispatch<E::Flush>() : phase.dispatch<E::Stop>();
    }
    bool finish(bool ok) noexcept {
        return ok ? phase.dispatch<E::Confirmed>() : phase.dispatch<E::Unconfirmed>();
    }
};
} // namespace tg
