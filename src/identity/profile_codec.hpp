#pragma once
#include "projection.hpp"
#include "repository_values.hpp"

namespace pal::native_v1::identity {
// Cold durable DTO conversion. The result owns all text and opaque values.
[[nodiscard]] std::optional<Snapshot> decode_profiles(Rows rows);
}
