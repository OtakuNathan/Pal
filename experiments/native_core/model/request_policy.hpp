#pragma once
#include "pal_native/request_policy_values.hpp"
#include <cstdint>
#include <optional>

namespace pal::native_v1::model::policy {
enum class EffortSettingCode { ok, invalid_declaration };
struct EffortSettingInput {
  std::vector<std::string> declared;
  std::optional<std::vector<std::string>> allowed;
  std::string persisted, default_level;
};
struct EffortSettingDecision {
  EffortSettingCode code;
  std::optional<std::string> effective;
  bool needs_persistence = false;
};
[[gnu::visibility("default")]] EffortSettingDecision resolve_effort_setting(EffortSettingInput input) noexcept;
[[gnu::visibility("default")]] Decision compile(Input input) noexcept;
[[gnu::visibility("default")]] RetainedDecision compile_retained(Input input) noexcept;
}
