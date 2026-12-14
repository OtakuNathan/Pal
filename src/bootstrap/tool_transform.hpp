#pragma once
#include <string>
#include <cstdint>

namespace pal::native_v1::bootstrap {
// A single history-free text transformation. The plugin cannot select
// an endpoint, a history scope, tools, credentials or continuation state.
struct TransformPolicy {
    std::uint64_t output_tokens{};
    double temperature{};
    [[nodiscard]] bool valid() const noexcept {
        return output_tokens > 0 && output_tokens <= 65535 && temperature >= 0 && temperature <= 2;
    }
};
struct ToolTransform {
    std::string instruction, source;
    TransformPolicy policy{};
};
struct ToolTransformResult {
    bool completed;
    std::string text;
};
}
