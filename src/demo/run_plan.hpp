#pragma once

#include "pal_native/python_edge.hpp"
#include "pal_native/resident.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace pal::native_v1::demo {

inline constexpr std::size_t kAllFixtures = static_cast<std::size_t>(-1);

// Where an injected control event takes its lease from: the live session (interrupt
// or teardown of the work in progress) or the lease the driver remembered before a
// successor was admitted (the duplicate receipt case).
enum class LeaseSource { current, remembered };

struct PostFixtures {
    std::size_t limit{kAllFixtures};
};
struct WaitGateStep {
    Gate gate;
};
struct ReleaseGateStep {
    Gate gate;
};
// A named hold owned by the experiment driver, not by a live service.
struct NamedHold {
    std::string name;
    bool enabled{false};
};
struct PostInterrupt {
    LeaseSource lease{LeaseSource::current};
};
struct PostTaskFinished {
    LeaseSource lease{LeaseSource::remembered};
};
struct RememberRunningLease {};
struct WaitIdle {};
// Ask the local scheduler what it would decide for this view; a probe reserves
// nothing and starts no work.
struct ProbeAdmission {
    TurnKind kind{TurnKind::background};
    Admission expected{Admission::barrier};
};
// A posted envelope is queued, not admitted: observe it pending on the local view.
struct ObserveQueuedUsers {
    std::size_t at_least{1};
    bool without_lease{true};
};
// A queued user takes its reservation once the holds are cleared.
struct WaitReserved {};
// The queued interjection is folded into the running chat at the post-batch safe
// point; it must not appear as a second lease.
struct WaitUsersConsumed {};
// The presented receipt must not have retargeted or released the running successor.
struct RequireSuccessorOwnership {};
// Remaining ingress, one new opening per genuine release.
struct PostRemainingOneByOne {};
struct PublishStopMarker {};
struct AwaitStopSignal {};

using PlanStep =
    std::variant<PostFixtures, WaitGateStep, ReleaseGateStep, NamedHold, PostInterrupt,
                 PostTaskFinished, RememberRunningLease, WaitIdle, ProbeAdmission,
                 ObserveQueuedUsers, WaitReserved, WaitUsersConsumed, RequireSuccessorOwnership,
                 PostRemainingOneByOne, PublishStopMarker, AwaitStopSignal>;

std::string_view gate_name(Gate gate);
std::string_view admission_name(Admission admission);

// The scripted driver program for one Replay: where the corpus envelopes are posted,
// which fixture rendezvous the driver waits at and releases, and which control events
// the driver applies itself. Everything else (faults, gates, frames, tool bodies) comes
// from the verified corpus and ordinary effect handling, so this program never copies
// fixture data and never invents a second script. The two lease races follow the
// shared ordered programs in pal_native_corpus.pyi (ScheduleRecord) exactly: named
// holds, indexed ingress, admission probes and the duplicate task receipt are applied at
// their declared boundaries, and reductions are observed through the local Resident.
std::vector<PlanStep> plan_for(Replay script);

// Writer incarnation that restores the same private point: no fresh ingress, no model
// send, no tool issue and no reply, so a full point is written on clean close.
std::vector<PlanStep> continuation_plan();

} // namespace pal::native_v1::demo
