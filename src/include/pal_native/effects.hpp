#pragma once

#include "pal_native/ir_ref.hpp"
#include "pal_native/ingress.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <type_traits>
#include <string>
#include <variant>
#include <vector>

namespace pal::native_v1 {

// Identity is local to a joined resident session. Generations and effect sequences
// are positive and never reused in that session; exhaustion fails closed.
enum class TurnKind { chat, background };
struct Lease {
    std::string turn_id;
    TurnKind kind;
    std::uint64_t generation;
};
struct Ticket {
    Lease owner;
    std::uint64_t sequence;
};
// Normalized conversational input only. binding names the edge-owned delivery
// binding; neither a later interjection nor a provider can redirect the reply.
struct UserInput {
    std::string message_id;
    // A registered envelope keeps its content at the owner named by binding.
    // An explicitly supplied empty text is still inline content.
    std::optional<std::string> text{std::in_place};
    std::string binding;
    // Immutable channel IR may outlive the pending FIFO through its history receipt.
    history::RegisteredBody body{};
    // New native provider bodies are owning values, not legacy capsules or JSON.
    std::optional<history::HumanBody> human_body{};
};
// A prepared internal runtime observation and its opening delivery authority
// are kept by the business owner, not turned into a synthetic user message.
// The reference names that immutable record for a single resident session.
struct BackgroundInput {
    std::string turn_id;
    std::uint64_t reference;
};
struct CallId {
    std::string value;
};
// Session- and ticket-checked references to edge-owned records, not serialized
// prompts, Python object addresses, provider keys, or transferable authority.
struct DraftRef {
    std::uint64_t value;
};
struct BatchRef {
    std::uint64_t value;
};
struct AcceptedText {
    ir::ResponseRef response;
    std::size_t bytes = 0;
};
struct TextRef {
    std::uint64_t value;
    AcceptedText source{};
}; // terminal answer text only
struct MidTextRef {
    std::uint64_t value;
    AcceptedText source{};
}; // continuing text from an accepted batch

enum class Persistence { saved, degraded, not_required };
struct Point {
    Persistence persistence;
};
struct Prepared {};
struct NeedsCompaction {
    std::uint64_t target_input_budget = 0;
    std::uint64_t reserved_output_tokens = 0;
};
struct TerminalFailure {
    TextRef explanation;
};
struct Merged {
    std::size_t acknowledged_prefix;
}; // ordered, only after append
struct Open {
    UserInput opening;
    using Result = Point;
};
struct OpenBackground {
    BackgroundInput opening;
    using Result = Point;
};
enum class RoundMode : std::uint8_t { ordinary, finalization };
enum class ToolLoopAdvice : std::uint8_t { continue_loop, finalize };
struct Preflight {
    RoundMode mode = RoundMode::ordinary;
    using Result = std::variant<Prepared, NeedsCompaction, TerminalFailure>;
};
struct Interject {
    std::vector<UserInput> prefix;
    using Result = Merged;
};
// Return only after transport/stream teardown, codec validation and response
// hooks. A draft is private: not L1 truth, not permission to execute a call.
struct Generate {
    RoundMode mode = RoundMode::ordinary;
    using Result = std::variant<DraftRef, NeedsCompaction, TerminalFailure>;
};
// Only a closed/unpublished round may compact. The resident decides the
// logical-turn limit; the Memory owner performs the atomic installation.
struct CompactionInstalled {};
struct CompactionUnchanged {};
struct CompactionRefused {
    TextRef explanation;
};
struct Compact {
    NeedsCompaction budget;
    bool limit_reached;
    using Result = std::variant<CompactionInstalled, CompactionRefused, CompactionUnchanged>;
};
struct Batch {
    BatchRef handle;
    std::vector<CallId> ordered_calls;
    std::variant<std::monostate, MidTextRef> mid_text;
};
struct Answer {
    TextRef final_text;
};
struct Accept {
    DraftRef draft;
    RoundMode mode = RoundMode::ordinary;
    using Result = std::variant<Batch, Answer>;
};
// Issue only the named next call of a published batch. A domain error is a
// real paired result, not transport uncertainty. Includes append of that call's
// actual result to active L1. A returned shell session is a completed call.
struct RecordedResult {
    CallId id;
    bool tool_ok;
    // Business stop advice cannot abandon an accepted batch; the reducer
    // drains all remaining members and seals it before interrupting.
    bool stop_after_batch = false;
    ToolLoopAdvice advice = ToolLoopAdvice::continue_loop;
};
struct CallPosition {
    std::size_t index, count;
    std::uint64_t sequence;
    constexpr CallPosition(std::size_t i, std::size_t n, std::uint64_t s) noexcept
        : index(i), count(n), sequence(s) {}
    constexpr bool valid() const noexcept {
        return index < count && index <= sequence &&
               sequence < std::numeric_limits<std::uint64_t>::max();
    }
};
struct Invoke {
    BatchRef batch;
    CallId id;
    CallPosition position;
    using Result = RecordedResult;
};
// Finish tool context after the complete batch (or finish an answer-only round),
// then checkpoint. A failed save leaves RAM truth and the last valid point intact.
struct AnswerRound {};
struct SealRound {
    std::variant<BatchRef, AnswerRound> round;
    using Result = Point;
};
// For a confirmed Batch with mid_text, present it once on the opening binding
// and settle this effect before the first Invoke. With no mid_text, skip it.
// This local presentation update has no reply ID, outbox slot or transport
// response. Even a presentation fault is not a terminal-reply observation.
struct UpdatePresented {};
struct PresentUpdate {
    MidTextRef text;
    using Result = UpdatePresented;
};
// Reply is terminal only. A matching success binds the local acceptance ID.
struct OutboxAccepted {
    std::string reply_id;
};
struct StreamAccepted {
    std::string update_id;
};
// A known local refusal settles delivery without undoing the already
// accepted assistant contribution. Unknown acceptance remains a Fault.
struct DeliveryRejected {
    std::string diagnostic;
};
struct Reply {
    TextRef text;
    using Result = std::variant<OutboxAccepted, StreamAccepted, DeliveryRejected>;
};
enum class ExitKind { completed, interrupted, aborted };
enum class FaultKind {
    schema,
    stale,
    unavailable,
    revoked,
    cancelled,
    outbox_rejected,
    closure_pending,
    transport,
    unsupported
};
// Extent qualifies ONLY the following operation-specific boundary. not_applied
// rules out crossing it, applied confirms it, uncertain proves neither. It is
// not a retry decision, a blanket rollback guarantee or proof of later stages.
// Open/OpenBackground: opening L1 turn begun (not its durable point).
// Preflight: preflight advice computed (not a model request).
// Interject: at least one input of the named prefix committed to L1; dequeue
// only the count certified by Merged or reconciled by matching message identity.
// Generate: provider request submitted (not draft completion or acceptance).
// Compact: atomic L1 replacement installed (not provider attempt completion).
// Accept: staged assistant contribution published as canonical L1 (not tool issue).
// Invoke: named call issued for execution (not confirmed success/result append).
// SealRound: completed round sealed in memory (not durable save or tool issue).
// PresentUpdate: continuing text accepted for local presentation (not outbox).
// Reply: local outbox accepted the terminal answer (not remote delivery).
// CloseTurn: RAM L1 turn settled (not checkpoint saved); see CloseReceipt.
enum class Extent { not_applied, applied, uncertain };
struct Fault {
    FaultKind kind;
    Extent extent;
    std::string diagnostic;
};

struct MemoryClosed {};
struct ClosePending {
    std::string reason;
}; // known unclosed: retain exact close obligation
struct CloseUnconfirmed {
    std::string reason;
}; // terminal for this session; no query or retry
// Retained by the resident after task exit. The original ticket and independent
// point observation identify the unresolved effect without sending another request.

// not_attempted is known skipped (e.g. early return on failed memory settlement);
// degraded means save attempted but no confirmed new durable point. unconfirmed
// means observation lost; never synthesize a point_saved or point_degraded event.
enum class ClosePoint { not_attempted, saved, degraded, unconfirmed };
struct UnconfirmedCloseResidue {
    Ticket original;
    CloseUnconfirmed memory;
    ClosePoint checkpoint;
};
struct CloseDiagnostic {
    FaultKind kind;
    std::string diagnostic;
};
struct CloseReceipt {
    std::variant<MemoryClosed, ClosePending, CloseUnconfirmed> memory;
    ClosePoint checkpoint;
    std::optional<CloseDiagnostic> diagnostic;
};
struct CloseTurn {
    ExitKind kind;
    std::string reason;
    using Result = CloseReceipt;
};
// Even a transport loss for an admitted CloseTurn returns both stage observations
// (unconfirmed only where unknown). Its extent is carried by memory itself:
// closed=applied, pending=not_applied, unconfirmed=uncertain. A known close
// retry is memory cleanup only; it never repeats tools, egress or a completed save.
template <class Op>
using Terminal = std::conditional_t<std::is_same_v<Op, CloseTurn>, CloseReceipt,
                                    std::variant<typename Op::Result, Fault>>;
// Each callback is for this operation only. An admitted operation produces one
// terminal, also on cancel/close. Delivery is nonblocking into
// reserved completion capacity, never inline dispatch of resident transitions.
template <class Op> struct Request {
    Ticket ticket;
    Op input;
    std::function<void(Terminal<Op>)> finish;
};
using Effect = std::variant<Request<Open>, Request<Preflight>, Request<Interject>,
                            Request<Generate>, Request<Accept>, Request<Invoke>, Request<SealRound>,
                            Request<Reply>, Request<CloseTurn>, Request<PresentUpdate>,
                            Request<OpenBackground>, Request<Compact>>;
enum class Enqueue { queued, full, closed, invalid, duplicate };

// Borrowed by exactly one Resident. submit transfers one owned call on queued;
// otherwise no work or callback, and no claim about a provider or outbox. Never
// block the FF loop on a Python await. The callback captures its original ticket;
// a stale or duplicate receipt cannot publish, free or retry another operation.
class EffectPort {
  public:
    // Fixture ports may deliberately lack real compaction. A production
    // owner declares this capability rather than synthesizing a compact.
    virtual bool supports_compaction() const noexcept {
        return false;
    }
    virtual bool requires_persistence() const noexcept {
        return true;
    }
    virtual Enqueue submit(Effect) noexcept = 0;
    // Idempotent request to abandon this unaccepted generation, not evidence of
    // cancellation or permission to issue another request before it settles.
    virtual void cancel_generation(Ticket const&) noexcept = 0;
    // An accepted batch keeps its authority, while optional recovery work
    // in its business owner can observe the exact matching stop boundary.
    virtual void stop_latched(Lease const&) noexcept {}
    virtual ~EffectPort() = default;
};

} // namespace pal::native_v1
