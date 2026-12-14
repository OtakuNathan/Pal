#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pal::native_v1::prompt {
// Only authored text can cross the facet boundary. Plugins cannot select
// a privileged role, shadow an identity or inject a history mutation.
struct DeveloperGuide {
    std::string section, title, text;
    std::int64_t priority;
};
struct ToolGuidance {
    bool discovery = false;
    std::vector<std::string> domains{};
    std::vector<DeveloperGuide> guides{};
};
using ToolGuidanceSource = std::function<ToolGuidance()>;
}
