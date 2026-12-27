#pragma once
#include <cstdint>
#include <string>

namespace pal::native_v1::model {
// Detached history/budget facts from the native owners; no history
// materialization or provider-specific rules belong in the control planner.
struct SwitchAdviceInput {
    std::string source_model, target_model;
    bool source_present, handoff, incompatible, budget_requires_compact;
    std::uint64_t target_budget, fixed_tokens, reserved_output;
};
struct SwitchAdviceReceipt {
    bool fixed_fits, compact_required;
    std::uint64_t history_budget, reserved_output;
};
inline SwitchAdviceReceipt switch_advice(SwitchAdviceInput input) noexcept {
    auto fixed = input.fixed_tokens == 0 ? 1 : input.fixed_tokens;
    if (input.target_budget && fixed >= input.target_budget)
        return {false, false, 0, input.reserved_output};
    bool cross = input.source_present && input.source_model != input.target_model && input.handoff;
    return {true, cross || input.incompatible || input.budget_requires_compact,
            input.target_budget ? input.target_budget - fixed : 0, input.reserved_output};
}
}
