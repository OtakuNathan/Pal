#pragma once
#include "epoch.hpp"
#include "tool_guidance.hpp"

namespace pal::native_v1::prompt {
[[nodiscard]] std::vector<EpochContribution> with_tool_authors(std::vector<EpochContribution>,
                                                               ToolGuidance);
// Built-in static developer contribution; no configuration, tool
// capability or per-turn author callback is needed.
[[nodiscard]] EpochContribution repository_work_contribution(bool cold);
// These authored system instructions do not assert mounted tool
// capabilities. They are installed only at the next fixed epoch.
[[nodiscard]] std::vector<EpochContribution>
    with_core_fixed_authors(std::vector<EpochContribution>);
}
