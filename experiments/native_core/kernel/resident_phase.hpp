// Generated phase relation: the kernel's transition lookup, rendered from the Jacquard
// DSL instead of a hand-written switch.
//
// resident_phase.inc is the single source. The TLA+ module under spec/ is emitted from
// the same file by Jacquard's emitter, and `tools/tla.py generate --check` fails if the
// committed copy drifts. Nothing here may be hand-edited to disagree with that file.
//
// The DSL is compiled in with SM_DEF, so the edge table is a constexpr array: the lookup
// cost is a scan of a handful of entries, and an undeclared pair has no successor by
// construction rather than by a default branch in a switch.

#pragma once

#include <cstddef>

#define SM_DEF "resident_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::phase_relation {

using Definition = jacquard::ResidentPhase;
using State = Definition::State;
using Event = Definition::Event;

constexpr std::size_t state_count() noexcept { return Definition::NS; }
constexpr std::size_t event_count() noexcept { return Definition::NE; }
constexpr std::size_t edge_count() noexcept { return Definition::kNumEdges; }

struct Edge {
    State from;
    Event event;
    State to;
};

constexpr Edge edge_at(std::size_t index) noexcept {
    return Edge{Definition::Tab::kEdges[index].from,
        Definition::Tab::kEdges[index].event,
        Definition::Tab::kEdges[index].to};
}

// First declared edge for (from, event). Declaration order is the lookup order, which
// is why a guarded fork in the DSL resolves the same way as the generated TLA+.
constexpr bool has_successor(State from, Event event) noexcept {
    for (std::size_t i = 0; i < Definition::kNumEdges; ++i) {
        if (Definition::Tab::kEdges[i].from == from
            && Definition::Tab::kEdges[i].event == event) {
            return true;
        }
    }
    return false;
}

constexpr State successor(State from, Event event) noexcept {
    for (std::size_t i = 0; i < Definition::kNumEdges; ++i) {
        if (Definition::Tab::kEdges[i].from == from
            && Definition::Tab::kEdges[i].event == event) {
            return Definition::Tab::kEdges[i].to;
        }
    }
    return State::COUNT;
}

}  // namespace pal::native_v1::phase_relation
