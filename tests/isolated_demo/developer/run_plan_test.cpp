#include "test_support.hpp"

#include "demo_input.hpp"
#include "run_plan.hpp"

#include <cstddef>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace pal::native_v1;
using namespace pal::native_v1::demo;

template <class T> T const* step_at(std::vector<PlanStep> const& steps, std::size_t index) {
    if (index >= steps.size()) {
        return nullptr;
    }
    return std::get_if<T>(&steps[index]);
}

void corpus_driven_scripts_inject_nothing() {
    Replay const scripts[] = {Replay::ordinary,         Replay::revoked_tool,
                              Replay::outbox_rejection, Replay::remote_failure,
                              Replay::transport_loss,   Replay::long_history};
    for (Replay const script : scripts) {
        auto const steps = plan_for(script);
        demo_test::require(steps.size() == 1, "a corpus-driven script has one step: " +
                                                  std::string{script_name(script)});
        if (steps.size() == 1) {
            auto const* post = std::get_if<PostFixtures>(&steps.front());
            demo_test::require(post != nullptr, "its only step posts corpus envelopes");
            if (post) {
                demo_test::require(post->limit == kAllFixtures,
                                   "it posts every verified envelope: " +
                                       std::string{script_name(script)});
            }
        }
    }
}

void priority_script_follows_the_shared_lease_race_program() {
    auto const steps = plan_for(Replay::priority_and_barriers);
    demo_test::require(steps.size() == 16, "the priority program has the declared step count");

    auto const* reset = step_at<NamedHold>(steps, 0);
    demo_test::require(reset != nullptr && reset->enabled && reset->name == "quiescing:reset",
                       "the reset hold is enabled first");
    auto const* shutdown = step_at<NamedHold>(steps, 1);
    demo_test::require(shutdown != nullptr && shutdown->enabled &&
                           shutdown->name == "quiescing:shutdown",
                       "the shutdown hold is enabled second, from idle");

    auto const* first = step_at<PostFixtures>(steps, 2);
    demo_test::require(first != nullptr && first->limit == 1,
                       "only the first envelope is posted, never the whole stream");

    auto const* pending = step_at<ObserveQueuedUsers>(steps, 3);
    demo_test::require(pending != nullptr && pending->at_least == 1 && pending->without_lease,
                       "the first envelope is observed pending with no lease");

    auto const* barred = step_at<ProbeAdmission>(steps, 4);
    demo_test::require(barred != nullptr && barred->kind == TurnKind::background &&
                           barred->expected == Admission::barrier,
                       "background admission is probed as barred under both holds");

    auto const* clear_reset = step_at<NamedHold>(steps, 5);
    demo_test::require(clear_reset != nullptr && !clear_reset->enabled &&
                           clear_reset->name == "quiescing:reset",
                       "only the reset hold is cleared next");
    auto const* still_barred = step_at<ProbeAdmission>(steps, 6);
    demo_test::require(still_barred != nullptr && still_barred->expected == Admission::barrier,
                       "the shutdown hold alone still bars background admission");

    auto const* clear_shutdown = step_at<NamedHold>(steps, 7);
    demo_test::require(clear_shutdown != nullptr && !clear_shutdown->enabled &&
                           clear_shutdown->name == "quiescing:shutdown",
                       "the shutdown hold is cleared last");

    demo_test::require(step_at<WaitReserved>(steps, 8) != nullptr,
                       "the queued chat then takes its reservation");
    auto const* tool_gate = step_at<WaitGateStep>(steps, 9);
    demo_test::require(tool_gate != nullptr && tool_gate->gate == Gate::first_tool_in_flight,
                       "the declared rendezvous is the first tool in flight");

    auto const* interjection = step_at<PostFixtures>(steps, 10);
    demo_test::require(interjection != nullptr && interjection->limit == 1,
                       "the interjection is posted while that call is held");
    auto const* queued = step_at<ObserveQueuedUsers>(steps, 11);
    demo_test::require(queued != nullptr && !queued->without_lease,
                       "the interjection is observed queued behind the running chat");

    auto const* release = step_at<ReleaseGateStep>(steps, 12);
    demo_test::require(release != nullptr && release->gate == Gate::first_tool_in_flight,
                       "the held gate is released after the interjection is queued");
    demo_test::require(
        step_at<WaitUsersConsumed>(steps, 13) != nullptr,
        "the interjection is folded at the safe point, never admitted as a second lease");
    demo_test::require(step_at<WaitIdle>(steps, 14) != nullptr,
                       "the turn finishes with a genuine release");
    demo_test::require(step_at<PostRemainingOneByOne>(steps, 15) != nullptr,
                       "remaining ingress follows one new opening per release");
}

void stale_script_follows_the_shared_lease_race_program() {
    auto const steps = plan_for(Replay::stale_teardown);
    demo_test::require(steps.size() == 9, "the stale program has the declared step count");

    auto const* first = step_at<PostFixtures>(steps, 0);
    demo_test::require(first != nullptr && first->limit == 1,
                       "only the first envelope is posted first");
    demo_test::require(step_at<RememberRunningLease>(steps, 1) != nullptr,
                       "the released lease is retained from the observation");
    demo_test::require(step_at<WaitIdle>(steps, 2) != nullptr,
                       "the first turn finishes normally with its matching task receipt");

    auto const* successor = step_at<PostFixtures>(steps, 3);
    demo_test::require(successor != nullptr && successor->limit == 1,
                       "the sole successor is posted only after that release");
    auto const* gate = step_at<WaitGateStep>(steps, 4);
    demo_test::require(gate != nullptr && gate->gate == Gate::model_stream_open,
                       "the declared rendezvous holds the successor's first send");

    auto const* duplicate = step_at<PostTaskFinished>(steps, 5);
    demo_test::require(duplicate != nullptr && duplicate->lease == LeaseSource::remembered,
                       "exactly one duplicate receipt for the retained lease is presented");
    demo_test::require(step_at<RequireSuccessorOwnership>(steps, 6) != nullptr,
                       "ownership is checked while the gate is still held");

    auto const* release = step_at<ReleaseGateStep>(steps, 7);
    demo_test::require(release != nullptr && release->gate == Gate::model_stream_open,
                       "the held gate is released after the ownership check");
    demo_test::require(step_at<WaitIdle>(steps, 8) != nullptr,
                       "the successor finishes normally with no further posts");
}

void stop_before_accept_interrupts_an_open_stream() {
    auto const steps = plan_for(Replay::stop_before_accept);
    demo_test::require(steps.size() == 4, "the pre-accept stop program has four steps");
    auto const* gate = step_at<WaitGateStep>(steps, 1);
    demo_test::require(gate != nullptr && gate->gate == Gate::model_stream_open,
                       "the driver waits at the model stream gate");
    auto const* interrupt = step_at<PostInterrupt>(steps, 2);
    demo_test::require(interrupt != nullptr && interrupt->lease == LeaseSource::current,
                       "the interrupt targets the live session");
    auto const* release = step_at<ReleaseGateStep>(steps, 3);
    demo_test::require(release != nullptr && release->gate == Gate::model_stream_open,
                       "the same gate is released afterwards");
}

void stop_after_accept_repeats_the_interrupt() {
    auto const steps = plan_for(Replay::stop_after_accept);
    std::size_t interrupts = 0;
    std::size_t releases = 0;
    for (PlanStep const& step : steps) {
        if (std::holds_alternative<PostInterrupt>(step)) {
            ++interrupts;
        }
        if (std::holds_alternative<ReleaseGateStep>(step)) {
            ++releases;
        }
    }
    demo_test::require(interrupts == 2, "a repeated interrupt is posted twice");
    demo_test::require(releases == 1, "the batch gate is released exactly once");
    auto const* gate = step_at<WaitGateStep>(steps, 1);
    demo_test::require(gate != nullptr && gate->gate == Gate::first_tool_in_flight,
                       "the repeated stimuli arrive at the first tool in flight");
}

void restart_stops_its_own_writer() {
    auto const steps = plan_for(Replay::restart);
    demo_test::require(steps.size() == 4, "the restart program has four steps");
    auto const* gate = step_at<WaitGateStep>(steps, 1);
    demo_test::require(gate != nullptr && gate->gate == Gate::accepted_round_saved,
                       "the writer waits at the durable round boundary");
    demo_test::require(step_at<PublishStopMarker>(steps, 2) != nullptr,
                       "the writer publishes its restart marker at the durable point");
    demo_test::require(step_at<AwaitStopSignal>(steps, 3) != nullptr,
                       "the writer then waits to be terminated");
    demo_test::require(continuation_plan().empty(),
                       "the restored writer restores and closes without new ingress");
}

void gate_and_admission_spellings_match_the_contract() {
    demo_test::require_equal(std::string{gate_name(Gate::model_stream_open)}, "model_stream_open",
                             "gate spelling");
    demo_test::require_equal(std::string{gate_name(Gate::first_tool_in_flight)},
                             "first_tool_in_flight", "gate spelling");
    demo_test::require_equal(std::string{gate_name(Gate::accepted_round_saved)},
                             "accepted_round_saved", "gate spelling");
    demo_test::require_equal(std::string{gate_name(Gate::delivery_pending)}, "delivery_pending",
                             "gate spelling");
    demo_test::require_equal(std::string{admission_name(Admission::eligible)}, "eligible",
                             "admission spelling");
    demo_test::require_equal(std::string{admission_name(Admission::barrier)}, "barrier",
                             "admission spelling");
    demo_test::require_equal(std::string{admission_name(Admission::user_priority)}, "user_priority",
                             "admission spelling");
}

} // namespace

int main() {
    corpus_driven_scripts_inject_nothing();
    priority_script_follows_the_shared_lease_race_program();
    stale_script_follows_the_shared_lease_race_program();
    stop_before_accept_interrupts_an_open_stream();
    stop_after_accept_repeats_the_interrupt();
    restart_stops_its_own_writer();
    gate_and_admission_spellings_match_the_contract();
    return demo_test::finish();
}
