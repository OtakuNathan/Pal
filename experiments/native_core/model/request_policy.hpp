#pragma once
#include "pal_native/request_policy_values.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>

namespace pal::native_v1::model::policy {
[[nodiscard]] constexpr std::optional<std::uint64_t> output_budget(std::optional<std::uint64_t> limit, std::optional<std::uint64_t> requested,
                                                                   std::uint64_t fallback) noexcept {
  if(!fallback || (requested && !*requested) || (limit && !*limit)) return {};
  auto ceiling = limit.value_or(requested ? maximum_output_tokens : fallback);
  auto budget = std::min(ceiling, maximum_output_tokens);
  if(requested) budget = std::min(budget, *requested);
  return budget;
}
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
