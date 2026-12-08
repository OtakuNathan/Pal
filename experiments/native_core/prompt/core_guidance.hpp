#pragma once
#include "epoch.hpp"

namespace pal::native_v1::prompt {
// Built-in static developer contribution; no configuration, tool
// capability or per-turn author callback is needed.
[[nodiscard]] EpochContribution repository_work_contribution(bool cold);
}
