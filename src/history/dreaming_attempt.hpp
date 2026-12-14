#pragma once
#include <optional>
#include <string_view>
#define SM_DEF "dreaming_attempt.inc"
#include <jacquard/machine.hpp>
namespace pal::native_v1::memory::attempt {
using Phase = jacquard::DreamingAttempt;
using State = Phase::State;
using Event = Phase::Event;
// Each resume reserves a fresh attempt. Generation, stamp and report equality
// are checked inside the caller's catalogue transaction.
inline std::optional<std::string_view> advance(State current, Event event) noexcept {
    auto edges = Phase::edges();
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i) {
        if (edges[i].from != current || edges[i].event != event)
            continue;
        switch (edges[i].to) {
        case State::Scheduled:
            return "scheduled";
        case State::Publishing:
            return "publishing";
        case State::Failed:
            return "failed";
        case State::Completed:
            return "completed";
        case State::COUNT:
            return {};
        }
    }
    return {};
}
}
