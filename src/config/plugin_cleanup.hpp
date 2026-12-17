#pragma once
#include <optional>
#include <string>
#include <vector>
#define SM_DEF "plugin_cleanup_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_cleanup {
using Phase = jacquard::PluginCleanupPhase;
using State = Phase::State;
using Event = Phase::Event;
enum class Code { ok, invalid, illegal, unavailable };
struct Command {
    Event event;
    std::vector<std::string> errors;
    bool membership_released;
};
struct Receipt {
    Code code;
    State state;
    bool started, released;
    std::vector<std::string> errors;
};
inline constexpr std::optional<State> target(State from, Event event) noexcept {
    auto edges = Phase::Tab::kEdges;
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == from && edges[i].event == event)
            return edges[i].to;
    return {};
}
// A unique per-generation value owner. This object can be observed after its
// membership is released, but cannot act on a replacement generation.
class Owner final {
    State state_ = State::Available;
    std::vector<std::string> errors_;
    Receipt result(Code code) const {
        return {code, state_, state_ == State::Retiring || state_ == State::ReleasedRetired,
                state_ == State::ReleasedAvailable || state_ == State::ReleasedRetired, errors_};
    }

  public:
    [[nodiscard]] Receipt observe() const {
        return result(Code::ok);
    }
    [[nodiscard]] Receipt apply(Command value) {
        if ((value.event == Event::Failure) != !value.errors.empty() ||
            (value.event == Event::Release) != value.membership_released)
            return result(Code::invalid);
        auto next = target(state_, value.event);
        if (!next)
            return result(Code::illegal);
        if (value.event == Event::Failure)
            errors_ = std::move(value.errors);
        state_ = *next;
        return result(Code::ok);
    }
};
}
