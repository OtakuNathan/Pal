#pragma once
#include <optional>
#include <string>

namespace pal::native_v1::model::cache_configuration {
enum class Mode { reminder, keep_alive };
struct Patch {
  std::optional<Mode> mode;
  std::optional<bool> enabled;
  std::optional<std::string> lead_seconds, min_prefix_tokens;
  [[nodiscard]] bool empty() const noexcept { return !mode && !enabled && !lead_seconds && !min_prefix_tokens; }
};
}
