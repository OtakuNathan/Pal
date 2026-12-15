#pragma once
#include "message_series.hpp"
#include <set>
#define SM_DEF "round_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::history {
struct RoundMachine final : jacquard::HistoryRoundPhase::Machine<RoundMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, RoundMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    [[nodiscard]] bool open() const noexcept {
        return state() == State::Open;
    }
};
static_assert(RoundMachine::validate_rulebook());
constexpr bool round_retirement_edge() noexcept {
    using D = jacquard::HistoryRoundPhase;
    for (auto const& edge : D::Tab::kEdges)
        if (edge.from == D::State::Open && edge.event == D::Event::Retire &&
            edge.to == D::State::Idle)
            return true;
    return false;
}
static_assert(round_retirement_edge());
struct RoundDraft {
    std::uint64_t base_token, revision;
    std::size_t prefix_count;
    // The closed prefix's tool identities are indexed once at round start.
    std::set<std::string, std::less<>> calls;
    ir::Message message;
    mutable MessageSeries snapshot;
    // Derived inventory for append-only native fragments of this exact draft.
    std::uint64_t delta_sequence = 0;
    std::set<std::string, std::less<>> delta_calls{};
    std::set<std::string, std::less<>> delta_items{};
};
struct RoundWire {
    std::uint64_t base_token, revision, prefix_count;
    std::string message_id, payload;
};
}
