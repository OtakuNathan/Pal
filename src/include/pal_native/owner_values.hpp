#pragma once

#include "effect_values.hpp"

#include <cstdint>
#include <functional>
#include <variant>
#include <vector>

namespace pal::native_v1 {

// Owner-local raw event envelopes retain their source payload and module
// authority. The native owner schedules only exact references and declared
// event classes. A user reference counts as pending user work even before
// the Python owner has normalized and transferred its channel input.
enum class OwnerEventKind { user, control, ordinary };
struct OwnerEventRef {
    std::uint64_t reference;
    OwnerEventKind kind;
};
struct OwnerEventBatch {
    std::vector<OwnerEventRef> events; // ordered; never exceeds requested capacity
    bool more; // another scan may bring additional source/derived observations
    // Distinct from more: a completed traversal that emitted a background
    // event can request another scan without indefinitely denying that event.
    bool unscanned_users_possible = false;
};
struct ScanSources {
    std::size_t capacity;
    using Result = OwnerEventBatch;
};
// A retry is valid only for the same unconsumed input, before transfer to the
// turn scheduler. Settled/refused consume the original ref; no implicit retry
// of business handlers that may already have performed effects.
enum class OwnerDispatchDisposition { settled, retry, refused };
struct OwnerDispatchResult {
    OwnerDispatchDisposition disposition;
    OwnerEventBatch derived;
};
struct DispatchOwnerEvent {
    OwnerEventRef event;
    std::size_t capacity;
    using Result = OwnerDispatchResult;
};
// A native deadline was due; this is a separate invocation disposition,
// not a second deadline receipt. Exact scope withdrawal still wins before
// the business callback starts.
struct OwnerTimerResult {};
struct RunTimerCallback {
    std::uint64_t reference;
    using Result = OwnerTimerResult;
};

template <class Op> using OwnerTerminal = std::variant<typename Op::Result, Fault>;
template <class Op> struct OwnerRequest {
    std::uint64_t attempt;
    Op input;
    std::function<void(OwnerTerminal<Op>)> finish;
};
using OwnerWork = std::variant<OwnerRequest<ScanSources>, OwnerRequest<DispatchOwnerEvent>,
                               OwnerRequest<RunTimerCallback>>;

}
