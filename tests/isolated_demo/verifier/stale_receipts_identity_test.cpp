// Verifier-owned boundary check for the stale task-receipt rendezvous helper.
//
// fenced_admission requires that a stale receipt is identified by its whole lease
// identity: "Stale receipts, including against a successor with the same turn ID, have
// no successor effects" and the shared observation contract states that "equal turn IDs
// with different kinds, generations or effect sequences differ"
// (include/pal_native/resident.hpp:35 and :59-63). The recorder therefore may return a
// rejected task-finished reduction only for the exact presented identity, and only for
// a task-finished reduction. This check is independent of the developer corpus.

#include "stale_receipts.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <variant>

namespace {

using namespace pal::native_v1;
using namespace pal::native_v1::demo;

int failures = 0;

void check(bool ok, std::string const& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

Lease lease(std::string turn_id, TurnKind kind, std::uint64_t generation) {
    return Lease{std::move(turn_id), kind, generation};
}

TraceObservation stale_event(Lease presented, TraceIdentity expected, Reduction attempted,
    ObservedPhase phase) {
    return TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>{
        TraceIdentity{presented}, RejectedReduction{attempted, expected, phase}};
}

// A presented receipt matches only the whole identity: same turn ID with another kind or
// generation is another lease, and a successor's own lease is not the presented one.
void identity_must_match_kind_and_generation() {
    StaleReceiptRecorder recorder;
    Lease const retained = lease("turn_1", TurnKind::chat, 1);
    recorder.observe(stale_event(retained, TraceIdentity{lease("turn_1", TurnKind::chat, 2)},
        Reduction::task_finished, ObservedPhase::running));

    auto const exact = recorder.task_receipt_for(lease("turn_1", TurnKind::chat, 1));
    check(exact.has_value(), "the exact presented lease finds its rejected receipt");
    if (exact) {
        check(exact->expected.turn_id == "turn_1" && exact->expected.generation == 2,
            "the awaited live lease is kept as observed");
        check(exact->phase == ObservedPhase::running, "the phase at rejection is kept");
    }

    check(!recorder.task_receipt_for(lease("turn_1", TurnKind::chat, 2)).has_value(),
        "another generation of the same turn ID is not the presented lease");
    check(!recorder.task_receipt_for(lease("turn_1", TurnKind::background, 1)).has_value(),
        "the same turn ID with another kind is not the presented lease");
    check(!recorder.task_receipt_for(lease("turn_2", TurnKind::chat, 1)).has_value(),
        "another turn ID is not the presented lease");
}

// Only a rejected task-finished reduction is the declared stimulus; a stale rejection of
// another reduction for the same lease must not satisfy the rendezvous.
void only_task_finished_rejections_are_recorded() {
    StaleReceiptRecorder recorder;
    Lease const retained = lease("turn_1", TurnKind::chat, 1);
    recorder.observe(stale_event(retained, TraceIdentity{lease("turn_2", TurnKind::chat, 1)},
        Reduction::admit, ObservedPhase::idle));
    check(!recorder.task_receipt_for(retained).has_value(),
        "a stale admission rejection is not a task receipt");

    // An unpaired expected identity cannot be compared, so it is not a usable receipt.
    recorder.observe(stale_event(retained, TraceIdentity{std::monostate{}},
        Reduction::task_finished, ObservedPhase::running));
    check(!recorder.task_receipt_for(retained).has_value(),
        "a task rejection without a live lease identity is not a usable receipt");
}

// The record is bounded and keeps the first observation for an identity, so a stray storm
// cannot grow it without limit.
void the_record_stays_bounded() {
    StaleReceiptRecorder recorder;
    Lease const retained = lease("turn_1", TurnKind::chat, 1);
    recorder.observe(stale_event(retained, TraceIdentity{lease("turn_2", TurnKind::chat, 1)},
        Reduction::task_finished, ObservedPhase::running));
    recorder.observe(stale_event(retained, TraceIdentity{lease("turn_3", TurnKind::chat, 1)},
        Reduction::task_finished, ObservedPhase::running));
    auto const first = recorder.task_receipt_for(retained);
    check(first.has_value() && first->expected.turn_id == "turn_2",
        "the first recorded rejection for an identity is the one that is kept");

    for (std::size_t index = 0; index < StaleReceiptRecorder::kCapacity + 2; ++index) {
        recorder.observe(stale_event(lease("turn_" + std::to_string(index + 10), TurnKind::chat, 9),
            TraceIdentity{lease("successor", TurnKind::chat, 10)}, Reduction::task_finished,
            ObservedPhase::running));
    }
    check(recorder.overflowed(), "the bounded record reports that it overflowed");
}

} // namespace

int main() {
    identity_must_match_kind_and_generation();
    only_task_finished_rejections_are_recorded();
    the_record_stays_bounded();
    if (failures != 0) {
        std::fprintf(stderr, "%d stale-receipt identity check(s) failed\n", failures);
        return 1;
    }
    std::printf("stale receipt identity checks passed\n");
    return 0;
}
