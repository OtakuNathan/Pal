#pragma once

#include "pal_native/resident_trace.hpp"

#include <cstddef>
#include <mutex>
#include <optional>
#include <vector>

namespace pal::native_v1::demo {

// One rejected task-finished reduction as the resident observed it: the presented
// identity, the live lease awaited at rejection and the phase before any mutation.
struct StaleTaskReceipt {
    Lease presented;
    Lease expected;
    ObservedPhase phase;
};

// Records rejected reductions observed on the resident's own loop, so a scripted
// program can rendezvous with a real observation instead of a timer or a repeated
// read. Only the typed TraceObservation alternative is inspected; Trace::detail is
// never parsed and no status is reconstructed from nearby marks. Bounded, so a
// stray storm cannot grow the record without limit, and safe to call from the
// resident loop while the driver thread reads.
class StaleReceiptRecorder {
  public:
    static constexpr std::size_t kCapacity = 8;

    void observe(TraceObservation const&) noexcept;
    // First recorded rejected task-finished reduction that presented `presented`.
    std::optional<StaleTaskReceipt> task_receipt_for(Lease const& presented) const;
    bool overflowed() const;

  private:
    mutable std::mutex mutex_;
    std::vector<StaleTaskReceipt> receipts_;
    bool overflowed_{false};
};

} // namespace pal::native_v1::demo
