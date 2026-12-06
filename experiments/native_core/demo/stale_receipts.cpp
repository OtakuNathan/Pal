#include "stale_receipts.hpp"

#include <type_traits>
#include <variant>

namespace pal::native_v1::demo {

void StaleReceiptRecorder::observe(TraceObservation const& observation) noexcept {
    try {
        std::visit(
            [this](auto const& event) {
                using Event = std::decay_t<decltype(event)>;
                if constexpr (Event::mark == Mark::stale) {
                    if (event.status.attempted != Reduction::task_finished) {
                        return;
                    }
                    auto const* presented = std::get_if<Lease>(&event.subject);
                    auto const* expected = std::get_if<Lease>(&event.status.expected);
                    if (presented == nullptr || expected == nullptr) {
                        return;
                    }
                    std::lock_guard<std::mutex> lock{mutex_};
                    if (receipts_.size() >= kCapacity) {
                        overflowed_ = true;
                        return;
                    }
                    receipts_.push_back(
                        StaleTaskReceipt{*presented, *expected, event.status.phase});
                }
            },
            observation);
    } catch (...) {
        // Losing a record only fails the rendezvous that needed it.
    }
}

std::optional<StaleTaskReceipt>
StaleReceiptRecorder::task_receipt_for(Lease const& presented) const {
    std::lock_guard<std::mutex> lock{mutex_};
    for (StaleTaskReceipt const& receipt : receipts_) {
        if (receipt.presented.turn_id == presented.turn_id &&
            receipt.presented.kind == presented.kind &&
            receipt.presented.generation == presented.generation) {
            return receipt;
        }
    }
    return std::nullopt;
}

bool StaleReceiptRecorder::overflowed() const {
    std::lock_guard<std::mutex> lock{mutex_};
    return overflowed_;
}

} // namespace pal::native_v1::demo
