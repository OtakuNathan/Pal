#pragma once
#include <optional>
#define SM_DEF "plugin_registration_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_registration {
using Phase = jacquard::PluginRegistrationPhase;
using State = Phase::State;
using Event = Phase::Event;
enum class Code { ok, illegal, unavailable };
struct Advance {
    Event event;
    bool owns;
};
struct Receipt {
    Code code;
    State phase;
    bool publishing;
    std::optional<Event> attempted{};
};
inline constexpr bool publishing(State phase) noexcept {
    return phase == State::Publishing || phase == State::Active;
}
inline constexpr std::optional<State> target(State phase, Event event, bool owns) noexcept {
    // Ownership is observed from the exact ModuleHandle registry binding,
    // never inferred merely from a lifecycle phase.
    bool requires_ownership = event == Event::Claim || event == Event::Publish ||
                              event == Event::Commit || event == Event::Retire ||
                              (event == Event::Retry && phase == State::Withdrawing);
    if (owns != requires_ownership)
        return {};
    auto edges = Phase::Tab::kEdges;
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == phase && edges[i].event == event)
            return edges[i].to;
    return {};
}
// Serialized by the owning interpreter at the current plugin callback
// boundary; an independent resident uses this value on its owner loop.
// No plugin callbacks, registration authority or external data are held.
class Owner final {
    State phase_ = State::Preparing;

  public:
    [[nodiscard]] Receipt observe() const noexcept {
        return {Code::ok, phase_, publishing(phase_)};
    }
    [[nodiscard]] Receipt advance(Advance value) noexcept {
        auto next = target(phase_, value.event, value.owns);
        if (!next)
            return {Code::illegal, phase_, publishing(phase_), value.event};
        phase_ = *next;
        return {Code::ok, phase_, publishing(phase_), value.event};
    }
    [[nodiscard]] Receipt retire(bool owns) noexcept {
        if (phase_ == State::Closed)
            return observe();
        auto event = phase_ == State::Cleaning || (phase_ == State::Withdrawing && owns)
                         ? Event::Retry
                     : owns ? Event::Retire
                            : Event::Abandon;
        return advance({event, owns});
    }
};
}
