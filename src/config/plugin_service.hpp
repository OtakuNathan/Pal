#pragma once
#include <array>
#include <cstdint>
#include <limits>
#define SM_DEF "plugin_service_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_service {
using Phase = jacquard::PluginServicePhase;
using S = Phase::State;
using E = Phase::Event;
using Number = std::uint64_t;
enum class Code { ok, stale, illegal, exhausted, early };
enum class Action { none, spawn, available, terminate, delay, unavailable, detached };
struct Step {
    Code code;
    Action action{};
    Number generation{}, delay_ms{};
};
// All input times are monotonic milliseconds from the same owner loop.
// A generation identifies a child, including one that failed to spawn.
// Never queue an invocation for replay when the child is replaced.
class Lifetime final {
    S state_ = S::Dormant;
    Number generation_{}, since_{}, delay_{};
    unsigned attempts_{};
    static constexpr std::array<Number, 3> delays{1000, 5000, 30000};
    static constexpr Number stable = 300000;
    bool advance(E event) noexcept {
        for (auto edge : Phase::Tab::kEdges) {
            if (edge.from == state_ && edge.event == event) {
                state_ = edge.to;
                return true;
            }
        }
        return false;
    }
    Step start(E event) noexcept {
        if (generation_ == std::numeric_limits<Number>::max())
            return {Code::exhausted};
        if (!advance(event))
            return {Code::illegal};
        if (event == E::Launch)
            attempts_ = 0;
        return {Code::ok, Action::spawn, ++generation_};
    }

  public:
    Lifetime() = default;
    Lifetime(Lifetime const&) = delete;
    Lifetime& operator=(Lifetime const&) = delete;
    bool admits(Number generation) const noexcept {
        return generation == generation_ && state_ == S::Ready;
    }
    S state() const noexcept {
        return state_;
    }
    Number generation() const noexcept {
        return generation_;
    }
    [[nodiscard]] Step launch() noexcept {
        return start(E::Launch);
    }
    [[nodiscard]] Step authenticated(Number generation, Number now) noexcept {
        if (!generation || generation != generation_)
            return {Code::stale};
        if (!advance(E::Handshake))
            return {Code::illegal};
        since_ = now;
        return {Code::ok, Action::available, generation_};
    }
    [[nodiscard]] Step stop(Number generation) noexcept {
        if (!generation || generation != generation_)
            return {Code::stale};
        if (advance(E::Cancel))
            return {Code::ok, Action::detached, generation_};
        if (!advance(E::Stop))
            return {Code::illegal};
        return {Code::ok, Action::terminate, generation_};
    }
    [[nodiscard]] Step exited(Number generation, Number now) noexcept {
        if (!generation || generation != generation_)
            return {Code::stale};
        if (advance(E::Exited))
            return {Code::ok, Action::detached, generation_};
        if (state_ != S::Starting && state_ != S::Ready)
            return {Code::illegal};
        if (state_ == S::Ready && now >= since_ && now - since_ >= stable)
            attempts_ = 0;
        if (attempts_ == delays.size() || generation_ == std::numeric_limits<Number>::max())
            return exhaust();
        if (!advance(E::Backoff))
            return {Code::illegal};
        since_ = now;
        delay_ = delays[attempts_++];
        return {Code::ok, Action::delay, generation_, delay_};
    }
    [[nodiscard]] Step timer_error(Number generation) noexcept {
        if (!generation || generation != generation_)
            return {Code::stale};
        if (state_ != S::Waiting)
            return {Code::illegal};
        return exhaust();
    }
    [[nodiscard]] Step retry(Number generation, Number now) noexcept {
        if (!generation || generation != generation_)
            return {Code::stale};
        if (state_ != S::Waiting)
            return {Code::illegal};
        if (now < since_ || now - since_ < delay_)
            return {Code::early};
        return start(E::Retry);
    }

  private:
    Step exhaust() noexcept {
        if (!advance(E::Exhaust))
            return {Code::illegal};
        return {Code::ok, Action::unavailable, generation_};
    }
};
}
