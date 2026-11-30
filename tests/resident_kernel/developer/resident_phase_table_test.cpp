// Developer corpus for the generated phase relation.
//
// The relation is rendered from the Jacquard DSL in
// experiments/native_core/kernel/resident_phase.inc. This corpus pins the accepted
// production relation (src/pal/core/scheduling.py PHASE_TRANSITIONS) exhaustively: every
// (state, event) pair is enumerated, so a DSL edit that silently changes the machine
// fails here instead of only on the paths some other test happens to walk.

#include "resident_phase.hpp"

#include <cstddef>
#include <cstdio>
#include <optional>

namespace relation = pal::native_v1::phase_relation;
using relation::Event;
using relation::State;

namespace {

int failures = 0;

void check(bool condition, char const* what) {
    if (condition) return;
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
}

struct Expectation {
    State from;
    Event event;
    std::optional<State> to;  // empty: the pair has no successor
};

// The accepted production relation, transcribed once as the expectation.
constexpr Expectation kExpected[] = {
    {State::Idle, Event::Admit, State::Running},
    {State::Idle, Event::ProgramFinished, std::nullopt},
    {State::Idle, Event::Cancel, std::nullopt},
    {State::Idle, Event::TaskFinished, std::nullopt},
    {State::Idle, Event::EffectCompletion, std::nullopt},

    {State::Running, Event::Admit, std::nullopt},
    {State::Running, Event::ProgramFinished, State::Finalizing},
    {State::Running, Event::Cancel, State::Finalizing},
    {State::Running, Event::TaskFinished, std::nullopt},
    {State::Running, Event::EffectCompletion, std::nullopt},

    {State::Finalizing, Event::Admit, std::nullopt},
    {State::Finalizing, Event::ProgramFinished, State::Finalizing},
    {State::Finalizing, Event::Cancel, State::Finalizing},
    {State::Finalizing, Event::TaskFinished, State::Idle},
    {State::Finalizing, Event::EffectCompletion, std::nullopt},
};

constexpr std::size_t kExpectedCount = sizeof(kExpected) / sizeof(kExpected[0]);

void test_generated_relation_matches_contract() {
    check(relation::state_count() == 3, "three phases are declared");
    check(relation::event_count() == 5, "five reduction events are declared");
    check(relation::edge_count() == 6, "the relation has exactly six edges");

    for (Expectation const& expectation : kExpected) {
        State const actual = relation::successor(expectation.from, expectation.event);
        bool const present = relation::has_successor(expectation.from, expectation.event);
        if (expectation.to.has_value()) {
            check(present, "declared pair has a successor");
            check(actual == *expectation.to, "declared pair reaches the contract target");
        } else {
            check(!present, "undeclared pair has no successor");
            check(actual == State::COUNT, "undeclared pair reports no target");
        }
    }
}

void test_every_edge_is_enumerated_once() {
    // The expectation table must cover the whole state x event space; a new state or
    // event added to the DSL fails here until the contract is restated deliberately.
    std::size_t const space = relation::state_count() * relation::event_count();
    check(kExpectedCount == space, "expectation covers every (state, event) pair");

    for (std::size_t i = 0; i < relation::edge_count(); ++i) {
        relation::Edge const edge = relation::edge_at(i);
        check(relation::successor(edge.from, edge.event) == edge.to,
            "successor agrees with the declared edge");
        std::size_t matches = 0;
        for (std::size_t j = 0; j < relation::edge_count(); ++j) {
            relation::Edge const other = relation::edge_at(j);
            if (other.from == edge.from && other.event == edge.event) ++matches;
        }
        check(matches == 1, "no (state, event) pair is declared twice");
    }
}

}  // namespace

int main() {
    test_generated_relation_matches_contract();
    test_every_edge_is_enumerated_once();
    if (failures) {
        std::fprintf(stderr, "phase relation corpus: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("phase relation corpus: all checks passed\n");
    return 0;
}
