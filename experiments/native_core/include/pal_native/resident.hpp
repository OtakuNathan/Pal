#pragma once

#include "effects.hpp"
#include <memory>
#include <set>

namespace pal::native_v1 {

struct Idle {};
struct Running { Lease owner; };
struct Finalizing { Lease owner; };
using Phase = std::variant<Idle, Running, Finalizing>;
struct View { Phase phase; std::set<std::string> barriers; std::size_t pending_users; bool other_work; };
// Same priority of reasons as scheduling.admission_reason; a decision is not a
// reservation. Background execution/handoff remains on the deployed Python path.
enum class Admission { eligible, barrier, running, finalizing, draining, user_priority };
Admission admission(View const&, TurnKind);

struct Interrupt { Lease owner; };
struct Barrier { std::string name; bool enabled; }; // distinct owners' named holds
struct TaskFinished { Lease owner; }; // native task receipt; not a force-release command
using Event = std::variant<UserInput, Interrupt, Barrier, TaskFinished>;
struct Limits { std::size_t queued_users, queued_events, outstanding_effects; }; // all >0, finite

enum class Mark { queued_user, reserved, admission_refused, safe_point, effect_submitted,
    effect_rejected, effect_completed, batch_accepted, result_recorded, stop_latched,
    local_reply_accepted, point_saved, point_degraded, program_finished, cleanup_pending,
    stale, illegal, released, failure };
// Semantic observation contract shared by the resident and the Python oracle.
// The active TraceEvent alternative determines the mark, its subject type and
// its status type together. detail is optional human prose, NEVER a status code.
enum class TraceOp { open, preflight, interject, generate, accept, invoke, seal_round, reply, close_turn, present_update };
struct TraceEffect { Ticket ticket; TraceOp op; };
using TraceOwner = std::variant<std::monostate, Lease>;
using TraceIdentity = std::variant<std::monostate, Lease, TraceEffect>;
struct AdmissionDenied { TurnKind requested; Admission reason; }; // exact admission() result; never eligible
struct FailureCode { FaultKind kind; Extent extent; }; // no exception text
// Completion records the receipt, not another admission decision. Normal tool
// domain errors are RecordedResult, not Fault. CloseTurn keeps BOTH stages.
enum class MemoryStatus { closed, pending, unconfirmed };
struct CloseCode { MemoryStatus memory; ClosePoint checkpoint; std::optional<FaultKind> diagnostic; };
using CompletionCode = std::variant<std::monostate, FailureCode, CloseCode>;
enum class Reduction { admit, program_finished, cancel, task_finished, effect_completion };
enum class ObservedPhase { idle, running, finalizing };
struct RejectedReduction { Reduction attempted; TraceIdentity expected; ObservedPhase phase; };
// For stale/illegal, subject is the PRESENTED identity (including the original
// sequence for a receipt), not a substituted successor. expected is the live
// lease for a scheduling event, the awaited ticket for an effect completion,
// or absent if none. phase is the phase at rejection, before any mutation.

template<Mark M, class Subject, class Status = std::monostate> struct TraceEvent {
    static constexpr Mark mark = M;
    Subject subject;
    Status status;
};
// v1 decision_or_status is the JSON value after each alternative below. Enum
// values are strings spelled exactly as declared; counts are JSON integers,
// tool_ok a boolean, missing optional values null, and IDs literal strings.
// identity(x) is null, [turn_id,kind,generation] for a lease, or
// [turn_id,kind,generation,op,sequence] for a ticket. ID relabeling, if any,
// is only the shared evidence reader's identity policy, never prose parsing.
// reduction(r) = [attempted,identity(subject),identity(expected),phase]; thus
// equal turn IDs with different kinds, generations or effect sequences differ.
using TraceObservation = std::variant<
    TraceEvent<Mark::queued_user, std::monostate, std::string>, // queued message_id
    TraceEvent<Mark::reserved, Lease>,                         // subject.kind
    TraceEvent<Mark::admission_refused, std::monostate, AdmissionDenied>, // [requested,reason]; candidate never reserved
    TraceEvent<Mark::safe_point, TraceEffect, Merged>,          // acknowledged_prefix (not offered size)
    TraceEvent<Mark::effect_submitted, TraceEffect>,            // "queued"
    TraceEvent<Mark::effect_rejected, TraceEffect, Enqueue>,    // non-queued enqueue result
    TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>, // see below
    TraceEvent<Mark::batch_accepted, TraceEffect>,              // null (Accept confirmed; calls in history)
    TraceEvent<Mark::result_recorded, TraceEffect, RecordedResult>, // [id.value,tool_ok]
    TraceEvent<Mark::stop_latched, Lease>,                      // "stop_after_batch"
    TraceEvent<Mark::local_reply_accepted, TraceEffect, OutboxAccepted>, // terminal Reply only: reply_id
    TraceEvent<Mark::point_saved, TraceEffect>,                 // "saved"
    TraceEvent<Mark::point_degraded, TraceEffect>,              // "degraded"
    TraceEvent<Mark::program_finished, Lease, ExitKind>,        // exit kind
    TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>,  // [memory,checkpoint,diagnostic]; memory != closed
    TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>,  // reduction(r); stale_owner
    TraceEvent<Mark::illegal, TraceIdentity, RejectedReduction>,// reduction(r); illegal_transition
    TraceEvent<Mark::released, Lease>,                          // subject.kind; only matching join
    TraceEvent<Mark::failure, TraceIdentity, FailureCode>       // [kind,extent]
>;
// admission_refused always has absent subject and null round, including when a
// live owner blocks the candidate. The blocker is not the subject of the refusal.
// failure identifies the work that failed, not the owner at observation time.
// Use the first applicable case:
//   1. Failure of a ticketed effect: TraceEffect with its original Ticket and op,
//      even if submission failed, the close is uncertain, or its task has joined.
//   2. Failure of reserved turn work outside a ticketed effect: the original Lease
//      (e.g. task startup after reservation or task teardown). No effect identity.
//   3. Otherwise: monostate (pre-reservation or session-wide failure, including a
//      session shutdown failure not attributable to a turn). No turn or effect identity.
// An unrelated live lease or in-flight ticket never changes that choice. Preserve
// the failed work's round if round-scoped; session and pre-reservation failures
// have null round. Do not reattribute a delayed failure to a successor.
// effect_completed: normal non-close receipt -> ["ok"]; Fault -> ["fault",kind,extent];
// CloseReceipt -> ["close",memory,checkpoint,diagnostic] (diagnostic.kind or null).
// TraceEffect always identifies the originating operation, even on queue rejection.
// For evidence, turn/generation come from the subject lease (or ticket.owner);
// effect_kind/sequence come only from TraceEffect. Missing components are null.
// round is the original 1-based model round for round-scoped work, null otherwise;
// never attribute a stale receipt to a successor's round. Both producers use these
// projections, without reconstructing status from nearby marks or Trace::detail.
struct Trace { TraceObservation observation; std::optional<std::uint64_t> round; std::string detail; };
// In-order bounded-cost observer on the resident loop, borrowed through join;
// no wait or reentrant drive. Evidence is out of band; not L1 or a provider prefix.
class Observer {
public:
    virtual void observe(Trace const&) noexcept = 0;
    virtual ~Observer() = default;
};
struct Drain {
    bool clean;
    std::vector<Fault> unresolved;
    std::optional<UnconfirmedCloseResidue> terminal_close;
};

// One FF bounded libuv event/effect/completion loop; Jacquard drives the actual
// synchronous phase transitions (not a model running alongside another scheduler).
// Reserve before task/L1 creation. Startup rollback affects only its own lease.
// Queued users have priority. An interjection is folded as one ordered prefix
// only at a running chat's production safe point, never during open tool protocol,
// first preflight or a held compaction ticket. Acknowledge committed prefix only;
// keep opening binding, redo preflight after append. Barriers do not change phase.
//
// Generate leaves a staged draft. The loop orders interrupt against authorizing
// Accept: if interrupt wins abandon draft; if Accept is in flight serialize the
// decision against its publication receipt. Only confirmed post-hook canonical
// assistant+batch publication confers tool authority. No partial/streamed batch.
// A present Batch::mid_text requires PresentUpdate before the first call. Trace
// its ticket as present_update (ordinary effect completion on success); never
// emit local_reply_accepted for it or interpret a presentation fault as an
// outbox rejection. A normal stop does not discard an already accepted batch.
// Repeated normal stop after acceptance latches, never cancels tools: issue each
// authorized call once, sequentially, commit real results and context, seal round,
// then interrupt-close without another model request. Otherwise continue preflight.
// On a final answer seal the round, queue reply, then close L1. Local queue receipt
// is not remote delivery. Failed/uncertain work stays diagnosable, never replayed.
//
// Program finish/cancel -> finalizing; repeated finish/cancel stays finalizing.
// Only the matching joined task receipt there releases the reservation.
// For each CloseReceipt emit point_saved/point_degraded only for that observed
// status, and report not_attempted/unconfirmed explicitly in the ticket's trace.
// Independently retain ClosePending as draining work (cleanup_pending) even
// after task join. CloseUnconfirmed is terminal for this Resident: other_work
// remains true even after matching teardown; no successor can be admitted.
// Never resubmit CloseTurn, query for settlement, or clear this fence from a
// late receipt. Join without waiting for confirmation: return clean=false and
// terminal_close with original ticket, reason and observed point on every drain.
// Only session destruction ends the fence; fresh startup uses normal restore,
// never replay of this ticket. A degraded save alone does not reopen closed RAM.
// Trace both stages under the original ticket so neither failure masks the other.
class Resident final {
public:
    // Positive capacities; borrowed port must already be restored/ready. Throws
    // on invalid limits or setup failure; no admission, worker or callback leaks.
    Resident(Limits, EffectPort&, Observer&);
    Resident(Resident const&) = delete;
    Resident& operator=(Resident const&) = delete;
    // Thread-safe nonblocking ingress. queued is not admission. Full/closed/invalid
    // causes no effect. Do not starve completion, cancellation or teardown behind
    // a full user queue. Bad identity/event ordering is diagnosed on reduction.
    Enqueue post(Event);
    View snapshot() const; // coherent value; never a live view or authority
    // Idempotent quiescence. Stop new admission, settle or diagnose owned work,
    // join all tasks/callbacks and the FF loop while the port is still alive.
    // Not called on its own loop. Destructor performs the same lifetime join.
    Drain stop_and_join();
    ~Resident();
private:
    class State;
    std::unique_ptr<State> state_;
};

} // namespace pal::native_v1
