#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace pal::native_v1::model::endpoints {
// Omitted and explicitly unset text are distinct. No wire, credential,
// enablement or model-strategy field is part of this human configuration DTO.
struct PresentationPatch {
    std::optional<std::optional<std::string>> display_name, notes;
    std::optional<std::int64_t> priority;
    [[nodiscard]] bool empty() const noexcept {
        return !display_name && !notes && !priority;
    }
};
}

namespace pal::native_v1::bootstrap {
int update_endpoint_presentation(std::string root, std::string endpoint,
                                 model::endpoints::PresentationPatch);
}
