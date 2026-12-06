#pragma once
#include "pal_native/prompt_ir.hpp"
#include <cstdint>
#include <optional>

namespace pal::native_v1::model::policy {
enum class Code { ok, configured_level_required, invalid_snapshot, invalid_level, unsupported_context, unsupported_budget, invalid_budget, invalid_limits };
enum class Configured { unresolved, invalid, selected };
struct Rules {
  std::uint8_t levels;
  std::uint64_t output_limit;
  bool manual_budget, reasoning_context;
  std::optional<ir::ReasoningContext> default_context;
};
struct Selection {
  Configured status;
  std::optional<ir::Thinking> level;
};
struct Input {
  Rules rules;
  std::uint64_t output;
  std::optional<ir::Thinking> level;
  std::optional<std::uint64_t> budget;
  std::optional<ir::ReasoningContext> context;
  ir::ThinkingSelection selection;
  Selection configured;
};
struct Decision {
  Code code;
  std::uint64_t output{};
  std::optional<ir::Thinking> level{};
  std::optional<std::uint64_t> budget{};
  std::optional<ir::ReasoningContext> context{};
};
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
struct RetainedDecision {
  Decision decision;
  std::optional<ir::ResolvedPolicy> resolved;
};
[[gnu::visibility("default")]] Decision compile(Input input) noexcept;
[[gnu::visibility("default")]] RetainedDecision compile_retained(Input input) noexcept;
}
