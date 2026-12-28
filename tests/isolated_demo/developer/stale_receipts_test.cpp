#include "test_support.hpp"

#include "stale_receipts.hpp"

#include <string>
#include <vector>

namespace {

using namespace pal::native_v1;
using namespace pal::native_v1::demo;

Lease lease(std::string turn_id, std::uint64_t generation) {
    return Lease{std::move(turn_id), TurnKind::chat, generation};
}

// The typed alternatives a failed reduction can carry. The driver may only rendezvous
// with the rejected task-finished reduction it actually presented.
TraceObservation stale_task_finished(Lease presented, Lease expected, ObservedPhase phase) {
    return TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>{
        TraceIdentity{presented},
        RejectedReduction{Reduction::task_finished, TraceIdentity{expected}, phase}};
}

void records_the_presented_duplicate_receipt() {
    StaleReceiptRecorder recorder;
    Lease const retained = lease("turn_1", 1);
    Lease const successor = lease("turn_2", 2);
    recorder.observe(stale_task_finished(retained, successor, ObservedPhase::running));

    auto const receipt = recorder.task_receipt_for(retained);
    demo_test::require(receipt.has_value(), "the presented duplicate receipt is recorded");
    if (receipt) {
        demo_test::require(receipt->presented.turn_id == "turn_1",
                           "the presented lease is retained");
        demo_test::require(receipt->expected.turn_id == "turn_2",
                           "the awaited live lease names the running successor");
        demo_test::require(receipt->phase == ObservedPhase::running,
                           "the phase at rejection is kept");
    }
    demo_test::require(!recorder.task_receipt_for(successor).has_value(),
                       "another lease does not match the recorded rejection");
    demo_test::require(!recorder.overflowed(), "one observation does not overflow the bound");
}

void ignores_other_reductions_and_marks() {
    StaleReceiptRecorder recorder;
    Lease const retained = lease("turn_1", 1);
    Lease const expected = lease("turn_2", 2);

    // A stale rejection of a different reduction is not the declared stimulus.
    TraceObservation const stale_admission =
        TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>{
            TraceIdentity{retained},
            RejectedReduction{Reduction::admit, TraceIdentity{expected}, ObservedPhase::running}};
    recorder.observe(stale_admission);
    demo_test::require(!recorder.task_receipt_for(retained).has_value(),
                       "a stale admission rejection is not a task receipt");

    // An ordinary queued-user observation is not a rejection at all.
    recorder.observe(
        TraceEvent<Mark::queued_user, std::monostate, std::string>{std::monostate{}, "message_1"});
    demo_test::require(!recorder.task_receipt_for(retained).has_value(),
                       "an unrelated observation records nothing");

    // A rejected reduction without the lease identities cannot be compared.
    TraceObservation const no_lease = TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>{
        TraceIdentity{std::monostate{}},
        RejectedReduction{Reduction::task_finished, TraceIdentity{std::monostate{}},
                          ObservedPhase::idle}};
    recorder.observe(no_lease);
    demo_test::require(!recorder.task_receipt_for(retained).has_value(),
                       "a rejection without a presented lease identity is not recorded");
}

void keeps_the_first_identity_and_stays_bounded() {
    StaleReceiptRecorder recorder;
    Lease const retained = lease("turn_1", 1);
    recorder.observe(stale_task_finished(retained, lease("turn_2", 2), ObservedPhase::running));
    recorder.observe(stale_task_finished(retained, lease("turn_3", 3), ObservedPhase::finalizing));

    auto const receipt = recorder.task_receipt_for(retained);
    demo_test::require(receipt.has_value(), "the first recorded rejection is available");
    if (receipt) {
        demo_test::require(receipt->expected.turn_id == "turn_2",
                           "the first observation for this lease is the one that is kept");
    }

    for (std::size_t index = 0; index < StaleReceiptRecorder::kCapacity + 2; ++index) {
        recorder.observe(stale_task_finished(lease("turn_" + std::to_string(index + 10), 9),
                                             lease("successor", 10), ObservedPhase::running));
    }
    demo_test::require(recorder.overflowed(), "the record is bounded and reports overflow");
}

} // namespace

int main() {
    records_the_presented_duplicate_receipt();
    ignores_other_reductions_and_marks();
    keeps_the_first_identity_and_stays_bounded();
    return demo_test::finish();
}
