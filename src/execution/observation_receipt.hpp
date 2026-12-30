#pragma once
#include "../execution/output_limit.hpp"
#include <pal_native/prompt_ir.hpp>

namespace pal::native_v1::execution {
// The first text uses the existing opening slot. Remaining texts are
// independent parts of that same message, with one claim for all captures.
struct ObservationExtras {
    std::vector<std::string> parts;
    std::vector<ir::SnapshotRef> snapshots;
    std::size_t bytes() const noexcept {
        std::size_t n = 0;
        for (auto it = parts.begin(); it != parts.end(); ++it)
            n += it->size();
        return n;
    }
};
using ObservationCapture = std::optional<ObservationExtras>;
// Produced on the observation worker before either active or idle delivery.
struct ObservationReceipt {
    std::string text;
    ObservationCapture capture{};
};
[[nodiscard]] std::optional<ObservationReceipt>
prepare_observation(std::vector<ObservationItem> items, std::string origin, std::string root);
void discard_observation(ObservationExtras extras, std::string root);
}
