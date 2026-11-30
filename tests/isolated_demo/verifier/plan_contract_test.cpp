// Verifier-owned contract checks for the scripted driver programs of the
// pal-native-demo entrypoint.
//
// Independent transcription (by this verifier) of the two ordered lease-race
// programs declared as ScheduleRecord in contracts/pal_native_corpus.pyi, plus the
// restore-only continuation, the corpus-driven scripts and the frozen enumerator
// spellings of include/pal_native/{resident,python_edge}.hpp. It asserts the order
// and boundaries the accepted contract requires, not the producer's own prose.

#include "demo_input.hpp"
#include "run_plan.hpp"

#include <cstddef>
#include <cstdio>
#include <string>
#include <variant>
#include <vector>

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

template <class T>
T const* at(std::vector<PlanStep> const& steps, std::size_t index) {
    if (index >= steps.size()) {
        return nullptr;
    }
    return std::get_if<T>(&steps[index]);
}

bool is_lease_race_probe(PlanStep const& step) {
    return std::holds_alternative<NamedHold>(step) ||
        std::holds_alternative<ProbeAdmission>(step) ||
        std::holds_alternative<ObserveQueuedUsers>(step) ||
        std::holds_alternative<WaitReserved>(step) ||
        std::holds_alternative<WaitUsersConsumed>(step) ||
        std::holds_alternative<RequireSuccessorOwnership>(step) ||
        std::holds_alternative<PostRemainingOneByOne>(step);
}

// pal_native_corpus.pyi, priority_and_barriers, step by step:
// 1. enable 'quiescing:reset' then 'quiescing:shutdown' from idle; post ingress[0];
//    observe it pending with no lease; probe background admission (barrier); clear
//    reset only and probe again (shutdown alone, still barrier); clear shutdown and
//    let the queued chat take its reservation.
// 2. while the first tool is held post ingress[1], observe it queued for this chat,
//    release the gate; it is acknowledged at the post-batch safe point and is not a
//    second lease.
// 3. only after genuine task release post any remaining ingress, one opening per
//    release.
void priority_program_matches_the_declared_order() {
    auto const steps = plan_for(Replay::priority_and_barriers);
    check(steps.size() == 16, "priority_and_barriers has the declared sixteen steps");

    auto const* reset_on = at<NamedHold>(steps, 0);
    check(reset_on != nullptr && reset_on->enabled && reset_on->name == "quiescing:reset",
        "priority step 1 enables 'quiescing:reset' first, from idle");
    auto const* shutdown_on = at<NamedHold>(steps, 1);
    check(shutdown_on != nullptr && shutdown_on->enabled &&
            shutdown_on->name == "quiescing:shutdown",
        "priority step 1 enables 'quiescing:shutdown' as the second distinct hold");

    auto const* first_post = at<PostFixtures>(steps, 2);
    check(first_post != nullptr && first_post->limit == 1,
        "priority step 1 posts only ingress[0]");
    auto const* pending = at<ObserveQueuedUsers>(steps, 3);
    check(pending != nullptr && pending->at_least == 1 && pending->without_lease,
        "priority step 1 observes ingress[0] pending with no lease");

    auto const* both_barred = at<ProbeAdmission>(steps, 4);
    check(both_barred != nullptr && both_barred->kind == TurnKind::background &&
            both_barred->expected == Admission::barrier,
        "priority step 1 probes background admission as barrier under both holds");

    auto const* reset_off = at<NamedHold>(steps, 5);
    check(reset_off != nullptr && !reset_off->enabled && reset_off->name == "quiescing:reset",
        "priority step 1 clears only 'quiescing:reset'");
    auto const* shutdown_barred = at<ProbeAdmission>(steps, 6);
    check(shutdown_barred != nullptr && shutdown_barred->kind == TurnKind::background &&
            shutdown_barred->expected == Admission::barrier,
        "priority step 1 probes background admission again with the shutdown hold alone");

    auto const* shutdown_off = at<NamedHold>(steps, 7);
    check(shutdown_off != nullptr && !shutdown_off->enabled &&
            shutdown_off->name == "quiescing:shutdown",
        "priority step 1 clears 'quiescing:shutdown' after the second probe");
    check(at<WaitReserved>(steps, 8) != nullptr,
        "priority step 1 lets the queued chat take its reservation after the holds clear");

    auto const* tool_gate = at<WaitGateStep>(steps, 9);
    check(tool_gate != nullptr && tool_gate->gate == Gate::first_tool_in_flight,
        "priority step 2 holds the declared first_tool_in_flight occurrence");

    auto const* interjection = at<PostFixtures>(steps, 10);
    check(interjection != nullptr && interjection->limit == 1,
        "priority step 2 posts ingress[1] while that call is held");
    auto const* queued_behind_chat = at<ObserveQueuedUsers>(steps, 11);
    check(queued_behind_chat != nullptr && queued_behind_chat->at_least == 1 &&
            !queued_behind_chat->without_lease,
        "priority step 2 observes the interjection queued behind the running chat");

    auto const* release = at<ReleaseGateStep>(steps, 12);
    check(release != nullptr && release->gate == Gate::first_tool_in_flight,
        "priority step 2 releases the held gate after the interjection is queued");
    check(at<WaitUsersConsumed>(steps, 13) != nullptr,
        "priority step 2 waits for the safe-point acknowledgement, not a second lease");

    check(at<WaitIdle>(steps, 14) != nullptr,
        "priority step 3 waits for genuine task release before more ingress");
    check(at<PostRemainingOneByOne>(steps, 15) != nullptr,
        "priority step 3 posts remaining ingress one opening per release");
}

// pal_native_corpus.pyi, stale_teardown:
// 1. post only ingress[0]; let it finish normally including its matching
//    task-finished reduction; retain the released lease.
// 2. post ingress[1], the sole successor; hold model_stream_open for its first send;
//    while held present exactly one duplicate TaskFinished for the retained lease;
//    wait for stale(task_finished) naming that old lease and the running successor;
//    check ownership while held; release the gate; the successor finishes with no
//    further posts.
void stale_program_matches_the_declared_order() {
    auto const steps = plan_for(Replay::stale_teardown);
    check(steps.size() == 9, "stale_teardown has the declared nine steps");

    auto const* first_post = at<PostFixtures>(steps, 0);
    check(first_post != nullptr && first_post->limit == 1,
        "stale step 1 posts only ingress[0] first");
    check(at<RememberRunningLease>(steps, 1) != nullptr,
        "stale step 1 retains the identity of the lease that is later released");
    check(at<WaitIdle>(steps, 2) != nullptr,
        "stale step 1 lets the first turn finish with its matching reduction");

    auto const* successor = at<PostFixtures>(steps, 3);
    check(successor != nullptr && successor->limit == 1,
        "stale step 2 posts ingress[1] as the sole successor");

    auto const* gate = at<WaitGateStep>(steps, 4);
    check(gate != nullptr && gate->gate == Gate::model_stream_open,
        "stale step 2 holds the declared model_stream_open occurrence");

    auto const* receipt = at<PostTaskFinished>(steps, 5);
    check(receipt != nullptr && receipt->lease == LeaseSource::remembered,
        "stale step 2 presents the duplicate receipt for the retained lease, not the live one");
    check(at<RequireSuccessorOwnership>(steps, 6) != nullptr,
        "stale step 2 checks successor ownership while the gate is still held");

    auto const* release = at<ReleaseGateStep>(steps, 7);
    check(release != nullptr && release->gate == Gate::model_stream_open,
        "stale step 2 releases the gate only after the receipt and the ownership check");
    check(at<WaitIdle>(steps, 8) != nullptr,
        "stale step 2 finishes the successor normally with no further posts");
}

// Exactly one duplicate receipt is presented in the whole plan set: the program
// declares one stale stimulus, and no other script may invent a second.
void exactly_one_duplicate_receipt_is_presented() {
    Replay const scripts[] = {Replay::ordinary, Replay::priority_and_barriers,
        Replay::stale_teardown, Replay::stop_before_accept, Replay::stop_after_accept,
        Replay::restart, Replay::revoked_tool, Replay::outbox_rejection,
        Replay::remote_failure, Replay::transport_loss, Replay::long_history};
    std::size_t receipts = 0;
    for (Replay const script : scripts) {
        for (PlanStep const& step : plan_for(script)) {
            if (std::holds_alternative<PostTaskFinished>(step)) {
                ++receipts;
            }
        }
    }
    check(receipts == 1, "exactly one duplicate task receipt is presented across all scripts");
}

// Every other script stays corpus-driven: it must not inject lease-race control
// events of its own (the fixture supplies faults, gates, frames and tool bodies).
void other_scripts_inject_no_lease_race_events() {
    Replay const corpus_driven[] = {Replay::ordinary, Replay::revoked_tool,
        Replay::outbox_rejection, Replay::remote_failure, Replay::transport_loss,
        Replay::long_history};
    for (Replay const script : corpus_driven) {
        auto const steps = plan_for(script);
        check(steps.size() == 1, std::string{"corpus-driven script "} +
                std::string{script_name(script)} + " has exactly one plan step");
        auto const* post = steps.size() == 1 ? std::get_if<PostFixtures>(&steps.front()) : nullptr;
        check(post != nullptr && post->limit == kAllFixtures,
            std::string{"corpus-driven script "} + std::string{script_name(script)} +
                " posts every verified envelope and nothing else");
    }
    Replay const control_scripts[] = {Replay::stop_before_accept, Replay::stop_after_accept,
        Replay::restart};
    for (Replay const script : control_scripts) {
        for (PlanStep const& step : plan_for(script)) {
            check(!is_lease_race_probe(step), std::string{"script "} +
                    std::string{script_name(script)} +
                    " does not inject lease-race probes or holds");
        }
    }
}

// cooperative_stop: an interrupt before acceptance issues no tools; after
// acceptance repeated interrupts drain the ordered batch. The plan must take the
// gate before the first interrupt and release it only after the last.
void stop_programs_take_and_release_the_declared_gates() {
    auto const before = plan_for(Replay::stop_before_accept);
    check(before.size() == 4, "stop_before_accept has the declared four steps");
    auto const* open_gate = at<WaitGateStep>(before, 1);
    check(open_gate != nullptr && open_gate->gate == Gate::model_stream_open,
        "stop_before_accept interrupts while the model stream is still open");
    auto const* first_interrupt = at<PostInterrupt>(before, 2);
    check(first_interrupt != nullptr && first_interrupt->lease == LeaseSource::current,
        "the pre-accept interrupt targets the live session");
    auto const* open_release = at<ReleaseGateStep>(before, 3);
    check(open_release != nullptr && open_release->gate == Gate::model_stream_open,
        "the pre-accept gate is released after the interrupt");

    auto const after = plan_for(Replay::stop_after_accept);
    std::size_t interrupts = 0;
    std::size_t first_interrupt_at = 0;
    std::size_t last_interrupt_at = 0;
    std::size_t release_at = 0;
    std::size_t gate_at = after.size();
    for (std::size_t index = 0; index < after.size(); ++index) {
        if (std::holds_alternative<PostInterrupt>(after[index])) {
            if (interrupts == 0) {
                first_interrupt_at = index;
            }
            last_interrupt_at = index;
            ++interrupts;
            auto const* interrupt = std::get_if<PostInterrupt>(&after[index]);
            check(interrupt->lease == LeaseSource::current,
                "every post-accept interrupt targets the live session");
        }
        if (std::holds_alternative<WaitGateStep>(after[index])) {
            auto const* gate = std::get_if<WaitGateStep>(&after[index]);
            check(gate->gate == Gate::first_tool_in_flight,
                "the post-accept interrupts arrive while the first tool is in flight");
            gate_at = index;
        }
        if (std::holds_alternative<ReleaseGateStep>(after[index])) {
            release_at = index;
        }
    }
    check(interrupts >= 2, "stop_after_accept repeats the interrupt (repeated stimuli are distinct rows)");
    check(gate_at < first_interrupt_at, "the batch gate is held before the first interrupt");
    check(release_at > last_interrupt_at,
        "the batch gate is released only after every interrupt has been posted");
}

// Restart incarnation 2 is restore-only: no fresh ingress, provider frames, tool
// responses or transport responses.
void continuation_plan_is_restore_only() {
    check(continuation_plan().empty(),
        "the restored writer adds no ingress, send, tool or reply step");
    auto const restart = plan_for(Replay::restart);
    check(restart.size() == 4, "restart has the declared four steps");
    auto const* durable = at<WaitGateStep>(restart, 1);
    check(durable != nullptr && durable->gate == Gate::accepted_round_saved,
        "restart stops at the accepted_round_saved durable boundary");
    check(at<PublishStopMarker>(restart, 2) != nullptr,
        "restart publishes its marker at the durable point before termination");
    check(at<AwaitStopSignal>(restart, 3) != nullptr,
        "restart waits to be terminated rather than saving a clean point");
}

// Frozen enumerator spellings: every enumerator of the shared contract maps to its
// exact name, so a name can never silently fall through to "unknown".
void enumerator_spellings_are_complete() {
    check(gate_name(Gate::model_stream_open) == "model_stream_open", "gate spelling model_stream_open");
    check(gate_name(Gate::first_tool_in_flight) == "first_tool_in_flight",
        "gate spelling first_tool_in_flight");
    check(gate_name(Gate::accepted_round_saved) == "accepted_round_saved",
        "gate spelling accepted_round_saved");
    check(gate_name(Gate::delivery_pending) == "delivery_pending", "gate spelling delivery_pending");

    Admission const admissions[] = {Admission::eligible, Admission::barrier, Admission::running,
        Admission::finalizing, Admission::draining, Admission::user_priority};
    for (Admission const admission : admissions) {
        check(admission_name(admission) != "unknown",
            "every Admission enumerator has its declared spelling");
    }
    check(admission_name(Admission::running) == "running", "admission spelling running");
    check(admission_name(Admission::finalizing) == "finalizing", "admission spelling finalizing");
    check(admission_name(Admission::draining) == "draining", "admission spelling draining");

    Replay const scripts[] = {Replay::ordinary, Replay::priority_and_barriers,
        Replay::stale_teardown, Replay::stop_before_accept, Replay::stop_after_accept,
        Replay::restart, Replay::revoked_tool, Replay::outbox_rejection,
        Replay::remote_failure, Replay::transport_loss, Replay::long_history};
    for (Replay const script : scripts) {
        check(script_name(script) != "unknown",
            "every ReplayName literal has its exact enumerator spelling");
    }
    check(wire_name(Wire::openai_completion) == "openai_completion",
        "wire spelling openai_completion");
    check(wire_name(Wire::anthropic_messages) == "anthropic_messages",
        "wire spelling anthropic_messages");
    check(mode_name(RunMode::differential) == "differential", "mode spelling differential");
    check(mode_name(RunMode::measure) == "measure", "mode spelling measure");
}

} // namespace

int main() {
    priority_program_matches_the_declared_order();
    stale_program_matches_the_declared_order();
    exactly_one_duplicate_receipt_is_presented();
    other_scripts_inject_no_lease_race_events();
    stop_programs_take_and_release_the_declared_gates();
    continuation_plan_is_restore_only();
    enumerator_spellings_are_complete();
    if (failures != 0) {
        std::fprintf(stderr, "%d plan-contract check(s) failed\n", failures);
        return 1;
    }
    std::printf("plan contract checks passed\n");
    return 0;
}
