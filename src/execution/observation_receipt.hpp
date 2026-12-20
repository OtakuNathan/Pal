#pragma once
#include <pal_native/prompt_ir.hpp>

namespace pal::native_v1::execution {
// Produced on the observation worker before either active or idle delivery.
struct ObservationReceipt {
    std::string text;
    std::optional<ir::SnapshotRef> capture{};
};
[[nodiscard]] std::optional<ObservationReceipt>
prepare_observation(std::string text, std::string origin, std::string root);
void discard_observation(ir::SnapshotRef ref, std::string root);
}
