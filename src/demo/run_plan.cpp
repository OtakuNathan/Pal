#include "run_plan.hpp"

namespace pal::native_v1::demo {
namespace {

// Exact hold names used by the shared lease-race program in pal_native_corpus.pyi.
// They stand in for two distinct maintenance holds; no service is invoked.
constexpr char kQuiescingReset[] = "quiescing:reset";
constexpr char kQuiescingShutdown[] = "quiescing:shutdown";

} // namespace

std::string_view gate_name(Gate gate) {
    switch (gate) {
    case Gate::model_stream_open:
        return "model_stream_open";
    case Gate::first_tool_in_flight:
        return "first_tool_in_flight";
    case Gate::accepted_round_saved:
        return "accepted_round_saved";
    case Gate::delivery_pending:
        return "delivery_pending";
    }
    return "unknown";
}

std::string_view admission_name(Admission admission) {
    switch (admission) {
    case Admission::eligible:
        return "eligible";
    case Admission::barrier:
        return "barrier";
    case Admission::running:
        return "running";
    case Admission::finalizing:
        return "finalizing";
    case Admission::draining:
        return "draining";
    case Admission::user_priority:
        return "user_priority";
    }
    return "unknown";
}

std::vector<PlanStep> plan_for(Replay script) {
    switch (script) {
    case Replay::ordinary:
    case Replay::revoked_tool:
    case Replay::outbox_rejection:
    case Replay::remote_failure:
    case Replay::transport_loss:
    case Replay::long_history:
        // Publication or failure changes at a corpus boundary: the driver only posts
        // the verified envelopes and lets real effect handling reach its gates.
        return {PostFixtures{kAllFixtures}};
    case Replay::priority_and_barriers:
        // Shared lease-race program, in order: two distinct named holds from idle, the
        // first envelope stays pending with no lease, admission is probed (barrier) under
        // both holds and under the shutdown hold alone, the holds clear one at a time,
        // the queued chat takes its reservation, a second envelope posted while the first
        // tool is in flight is folded at the post-batch safe point rather than admitted,
        // and remaining ingress follows genuine releases only.
        return {NamedHold{kQuiescingReset, true},
                NamedHold{kQuiescingShutdown, true},
                PostFixtures{1},
                ObserveQueuedUsers{1, true},
                ProbeAdmission{TurnKind::background, Admission::barrier},
                NamedHold{kQuiescingReset, false},
                ProbeAdmission{TurnKind::background, Admission::barrier},
                NamedHold{kQuiescingShutdown, false},
                WaitReserved{},
                WaitGateStep{Gate::first_tool_in_flight},
                PostFixtures{1},
                ObserveQueuedUsers{1, false},
                ReleaseGateStep{Gate::first_tool_in_flight},
                WaitUsersConsumed{},
                WaitIdle{},
                PostRemainingOneByOne{}};
    case Replay::stale_teardown:
        // Shared lease-race program, in order: the first envelope finishes normally with
        // its matching task receipt while its released lease is retained, the sole
        // successor is posted, the declared gate hold applies to the successor's first
        // send, exactly one duplicate task receipt for the retained lease is presented
        // while held, ownership is checked on the successor, then the gate is released and
        // the successor finishes with no further posts.
        return {PostFixtures{1},
                RememberRunningLease{},
                WaitIdle{},
                PostFixtures{1},
                WaitGateStep{Gate::model_stream_open},
                PostTaskFinished{LeaseSource::remembered},
                RequireSuccessorOwnership{},
                ReleaseGateStep{Gate::model_stream_open},
                WaitIdle{}};
    case Replay::stop_before_accept:
        // Interrupt while the model stream is still open: no tool may be issued.
        return {PostFixtures{kAllFixtures}, WaitGateStep{Gate::model_stream_open},
                PostInterrupt{LeaseSource::current}, ReleaseGateStep{Gate::model_stream_open}};
    case Replay::stop_after_accept:
        // Repeated interrupts after acceptance latch the stop; the driver still has to
        // release the gate for the whole ordered batch to drain.
        return {PostFixtures{kAllFixtures}, WaitGateStep{Gate::first_tool_in_flight},
                PostInterrupt{LeaseSource::current}, PostInterrupt{LeaseSource::current},
                ReleaseGateStep{Gate::first_tool_in_flight}};
    case Replay::restart:
        // Hold this writer at the durable round point and wait to be terminated, so the
        // point is abandoned by a dead process and never by a clean save.
        return {PostFixtures{kAllFixtures}, WaitGateStep{Gate::accepted_round_saved},
                PublishStopMarker{}, AwaitStopSignal{}};
    }
    return {};
}

std::vector<PlanStep> continuation_plan() {
    return {};
}

} // namespace pal::native_v1::demo
