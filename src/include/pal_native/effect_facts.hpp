#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace pal::native_v1 {
// Receipts and their semantic identities are plain values. Observing a
// receipt does not require access to an effect port or the underlying IR.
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

struct CallId {
    std::string value;
};

enum class Persistence { saved, degraded, not_required };

struct Merged {
    std::size_t acknowledged_prefix;
}; // ordered, only after append

enum class ToolLoopAdvice : std::uint8_t { continue_loop, finalize };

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

// Reply is terminal only. A matching success binds the local acceptance ID.
struct OutboxAccepted {
    std::string reply_id;
};
struct StreamAccepted {
    std::string update_id;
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

// not_attempted is known skipped (e.g. early return on failed memory settlement);
// degraded means save attempted but no confirmed new durable point. unconfirmed
// means observation lost; never synthesize a point_saved or point_degraded event.
enum class ClosePoint { not_attempted, saved, degraded, unconfirmed };

enum class Enqueue { queued, full, closed, invalid, duplicate };
}
