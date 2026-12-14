#pragma once
#include <optional>
#include <cstddef>
#define SM_DEF "dreaming_batch.inc"
#include <jacquard/machine.hpp>
namespace pal::native_v1::dreaming::batch {
using Machine = jacquard::DreamingBatch;
using State = Machine::State;
using Event = Machine::Event;
inline std::optional<State> advance(State current, Event event) noexcept {
    auto edges = Machine::edges();
    for (std::size_t i = 0; i < Machine::kNumEdges; ++i)
        if (edges[i].from == current && edges[i].event == event)
            return edges[i].to;
    return {};
}
}
