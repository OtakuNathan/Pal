#pragma once
#include <cstdint>
#include <optional>
#include <string>
#define SM_DEF "compact_run_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::history {
// Stable wire values, independent of declaration order in the DSL.
enum class RunPhase : int { running = 1, ready = 2, committed = 3, cancelled = 4, failed = 5 };
struct RunView {
    RunPhase phase;
    std::string candidate_id;
    std::uint64_t committed_revision = 0;
};
struct RunMachine final : jacquard::CompactRunPhase::Machine<RunMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, RunMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    [[nodiscard]] RunPhase phase() const noexcept {
        switch (state()) {
        case State::Running:
            return RunPhase::running;
        case State::Ready:
            return RunPhase::ready;
        case State::Committed:
            return RunPhase::committed;
        case State::Cancelled:
            return RunPhase::cancelled;
        case State::Failed:
            return RunPhase::failed;
        case State::COUNT:
            break;
        }
        // Only the generated machine may construct its state.
        __builtin_unreachable();
    }
};
static_assert(RunMachine::validate_rulebook());
struct RunRecord {
    RunMachine machine;
    std::string candidate_id;
    std::uint64_t committed_revision = 0;
    [[nodiscard]] RunView view() const {
        return {machine.phase(), candidate_id, committed_revision};
    }
};
} // namespace pal::native_v1::history
