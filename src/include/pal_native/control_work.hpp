#pragma once

#include "effects.hpp"
#include "receipt_sink.hpp"

#include <functional>
#include <variant>

namespace pal::native_v1 {

// Resident-exclusive control work owns an independent, exact hold. Its
// business operation can await on the service owner while FF continues to
// accept receipts, raw events and cancellation. Only a matching release
// unblocks admission; a name-only Barrier cannot release this lease.
enum class ControlWorkKind {
    idle_operation,
    context_change,
    memory_maintenance,
    reset,
    temporary_turn
};
struct ControlLease {
    std::uint64_t reference;
    ControlWorkKind kind;
};
enum class ControlUnavailable {
    closing,
    cancelled,
    stale,
    barrier,
    active_turn,
    pending_users,
    pending_sources,
    owner_busy,
    unresolved_close
};
struct ControlClaimed {
    ControlLease owner;
};
struct ControlRefused {
    ControlUnavailable reason;
};
using ControlClaimReceipt = std::variant<ControlClaimed, ControlRefused>;
struct ControlOffer {
    ControlLease owner;
    // Zero for a caller outside the serial owner-work lane; otherwise the
    // exact current attempt is the invoking handler, not competing work.
    std::uint64_t origin_owner_attempt;
    ReceiptSink<ControlClaimReceipt> receive;
};
enum class ControlReleaseDisposition { released, stale };
struct ControlRelease {
    ControlLease owner;
    ReceiptSink<ControlReleaseDisposition> receive;
    // Only a successful authoritative Memory reset can discard a known
    // pending/unconfirmed L1 close; a failed reset releases only its hold.
    bool reset_committed = false;
};

} // namespace pal::native_v1
