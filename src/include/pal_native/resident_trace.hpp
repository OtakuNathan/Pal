#pragma once
#include "effect_facts.hpp"
#include <optional>
#include <variant>

namespace pal::native_v1 {
// Same priority of reasons as scheduling.admission_reason; a decision is not a
// reservation. Only the native reducer accepts a background offer.
enum class Admission { eligible, barrier, running, finalizing, draining, user_priority };

struct Limits {
  std::size_t queued_users, queued_events, outstanding_effects;
}; // all >0, finite

enum class Mark {
  queued_user,
  reserved,
  admission_refused,
  safe_point,
  effect_submitted,
  effect_rejected,
  effect_completed,
  batch_accepted,
  result_recorded,
  stop_latched,
  local_reply_accepted,
  point_saved,
  point_degraded,
  program_finished,
  cleanup_pending,
  stale,
  illegal,
  released,
  failure,
  terminal_stream_accepted
};
// Semantic observation contract shared by the resident and the Python oracle.
// The active TraceEvent alternative determines the mark, its subject type and
// its status type together. detail is optional human prose, NEVER a status code.
enum class TraceOp { open, preflight, interject, generate, accept, invoke, seal_round, reply, close_turn, present_update, compact };
struct TraceEffect {
  Ticket ticket;
  TraceOp op;
};
using TraceOwner = std::variant<std::monostate, Lease>;
using TraceIdentity = std::variant<std::monostate, Lease, TraceEffect>;
struct AdmissionDenied {
  TurnKind requested;
  Admission reason;
}; // exact admission() result; never eligible
struct FailureCode {
  FaultKind kind;
  Extent extent;
}; // no exception text
// Completion records the receipt, not another admission decision. Normal tool
// domain errors are RecordedResult, not Fault. CloseTurn keeps BOTH stages.
enum class MemoryStatus { closed, pending, unconfirmed };
struct CloseCode {
  MemoryStatus memory;
  ClosePoint checkpoint;
  std::optional<FaultKind> diagnostic;
};

using CompletionCode = std::variant<std::monostate, FailureCode, CloseCode>;
enum class Reduction { admit, program_finished, cancel, task_finished, effect_completion };
enum class ObservedPhase { idle, running, finalizing };
struct RejectedReduction {
  Reduction attempted;
  TraceIdentity expected;
  ObservedPhase phase;
};
// For stale/illegal, subject is the PRESENTED identity (including the original
// sequence for a receipt), not a substituted successor. expected is the live
// lease for a scheduling event, the awaited ticket for an effect completion,
// or absent if none. phase is the phase at rejection, before any mutation.

template <Mark M, class Subject, class Status = std::monostate> struct TraceEvent {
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
using TraceObservation = std::variant<TraceEvent<Mark::queued_user, std::monostate, std::string>,              // queued message_id
                                      TraceEvent<Mark::reserved, Lease>,                                       // subject.kind
                                      TraceEvent<Mark::admission_refused, std::monostate, AdmissionDenied>,    // [requested,reason]; candidate never reserved
                                      TraceEvent<Mark::safe_point, TraceEffect, Merged>,                       // acknowledged_prefix (not offered size)
                                      TraceEvent<Mark::effect_submitted, TraceEffect>,                         // "queued"
                                      TraceEvent<Mark::effect_rejected, TraceEffect, Enqueue>,                 // non-queued enqueue result
                                      TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>,         // see below
                                      TraceEvent<Mark::batch_accepted, TraceEffect>,                           // null (Accept confirmed; calls in history)
                                      TraceEvent<Mark::result_recorded, TraceEffect, RecordedResult>,          // [id.value,tool_ok]
                                      TraceEvent<Mark::stop_latched, Lease>,                                   // "stop_after_batch"
                                      TraceEvent<Mark::local_reply_accepted, TraceEffect, OutboxAccepted>,     // terminal Reply only: reply_id
                                      TraceEvent<Mark::terminal_stream_accepted, TraceEffect, StreamAccepted>, // terminal stream: update_id
                                      TraceEvent<Mark::point_saved, TraceEffect>,                              // "saved"
                                      TraceEvent<Mark::point_degraded, TraceEffect>,                           // "degraded"
                                      TraceEvent<Mark::program_finished, Lease, ExitKind>,                     // exit kind
                                      TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>,   // [memory,checkpoint,diagnostic]; memory != closed
                                      TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>,   // reduction(r); stale_owner
                                      TraceEvent<Mark::illegal, TraceIdentity, RejectedReduction>, // reduction(r); illegal_transition
                                      TraceEvent<Mark::released, Lease>,                           // subject.kind; only matching join
                                      TraceEvent<Mark::failure, TraceIdentity, FailureCode>        // [kind,extent]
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
struct Trace {
  TraceObservation observation;
  std::optional<std::uint64_t> round;
  std::string detail;
};
}
