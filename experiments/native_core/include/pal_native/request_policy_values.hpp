#pragma once
#include "pal_native/prompt_ir.hpp"
#include <cstdint>
#include <optional>
#include <string_view>

namespace pal::native_v1::model::policy {
inline constexpr std::uint64_t maximum_output_tokens = 65535;
inline constexpr std::string_view level_vocabulary[] = {"off",  "minimal", "low", "medium",
                                                        "high", "xhigh",   "max"};
inline constexpr std::optional<ir::Thinking> level_index(std::string_view text) noexcept {
    for (std::size_t i = 0; i < std::size(level_vocabulary); ++i)
        if (level_vocabulary[i] == text)
            return static_cast<ir::Thinking>(i);
    return {};
}
enum class Code {
    ok,
    configured_level_required,
    invalid_snapshot,
    invalid_level,
    unsupported_context,
    unsupported_budget,
    invalid_budget,
    invalid_limits
};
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
struct RetainedDecision {
    Decision decision;
    std::optional<ir::ResolvedPolicy> resolved;
};
enum class OutputSource { requested, fallback };
struct Request {
    std::uint64_t output;
    std::optional<ir::Thinking> level;
    std::optional<std::uint64_t> budget;
    std::optional<ir::ReasoningContext> context;
    ir::ThinkingSelection selection;
    Selection configured;
    OutputSource output_source = OutputSource::requested;
};
}
