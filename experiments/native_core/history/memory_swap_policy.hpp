#pragma once
#include <array>
#include <optional>
#include <string_view>
#define SM_DEF "memory_swap_phase.inc"
#include <jacquard/machine.hpp>

namespace pal::native_v1::memory::swap {
using Phase = jacquard::MemorySwapPhase;
using State = Phase::State;
using Event = Phase::Event;
struct Facts {
    bool source_current = false, caught_up = false, fenced = false, published = false,
         indexed = false;
};
inline constexpr std::array<std::string_view, 8> states{"preparing", "copying",   "catching_up",
                                                        "ready",     "committed", "indexing",
                                                        "complete",  "superseded"};
inline constexpr std::array<std::string_view, 10> events{
    "snapshot", "copied", "verified", "commit",    "retry",
    "recover",  "index",  "indexed",  "supersede", "abandon"};
inline std::optional<State> state(std::string_view name) noexcept {
    for (std::size_t i = 0; i < states.size(); ++i)
        if (states[i] == name)
            return static_cast<State>(i);
    return {};
}
inline std::string_view spelling(State value) noexcept {
    return states[static_cast<std::size_t>(value)];
}
inline std::optional<Event> event(std::string_view name) noexcept {
    for (std::size_t i = 0; i < events.size(); ++i)
        if (events[i] == name)
            return static_cast<Event>(i);
    return {};
}
inline bool precommit(State value) noexcept {
    return value <= State::Ready;
}
inline bool can_publish(State value, Facts facts) noexcept {
    return value == State::Ready && facts.source_current && facts.caught_up && facts.fenced &&
           !facts.published;
}
enum class Launch { ignore, supersede, run };
inline Launch launch(State value, Facts facts, bool paused) noexcept {
    if (value == State::Complete || value == State::Superseded)
        return Launch::ignore;
    if (!facts.published &&
        (value == State::Committed || value == State::Indexing || !facts.source_current))
        return Launch::supersede;
    return paused ? Launch::ignore : Launch::run;
}
inline bool guard(State source, Event command, Facts facts) noexcept {
    switch (command) {
    case Event::Abandon:
        return !facts.published;
    case Event::Snapshot:
    case Event::Retry:
        return facts.source_current && !facts.published;
    case Event::Copied:
        return !facts.published;
    case Event::Verified:
        return facts.source_current && facts.caught_up && facts.fenced && !facts.published;
    case Event::Commit:
        return facts.published && facts.fenced && facts.caught_up;
    case Event::Recover:
    case Event::Index:
        return facts.published;
    case Event::Indexed:
        return facts.published && facts.indexed;
    case Event::Supersede:
        return !facts.published && (!precommit(source) || !facts.source_current);
    default:
        return false;
    }
    return false;
}
inline int policy(unsigned operation, unsigned state_number, unsigned mask) noexcept {
    if (state_number >= states.size() || mask > 63 || operation > 1)
        return -1;
    Facts facts{bool(mask & 1), bool(mask & 2), bool(mask & 4), bool(mask & 8), bool(mask & 16)};
    auto value = static_cast<State>(state_number);
    return operation == 0 ? static_cast<int>(can_publish(value, facts))
                          : static_cast<int>(launch(value, facts, bool(mask & 32)));
}
inline std::optional<State> transition(State source, Event command, Facts facts) noexcept {
    if (!guard(source, command, facts))
        return {};
    auto edges = Phase::edges();
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == source && edges[i].event == command)
            return edges[i].to;
    return {};
}
}
