#pragma once
#include <cstdint>
#include <array>
#include "transfer.hpp"
#include <string>

namespace pal::native_v1::model {
// Detached history/budget facts from the native owners; no history
// materialization or provider-specific rules belong in the control planner.
struct SwitchAdviceInput {
    std::string source_model, target_model;
    bool source_present, handoff, incompatible, budget_requires_compact;
    std::uint64_t target_budget, fixed_tokens, reserved_output;
};
enum class SwitchStrategy : std::uint8_t { direct, native_compact, semantic_compact };
struct SwitchTable {
    using S = SwitchStrategy;
    // Index by [can replay within budget][can transfer a new native window].
    std::array<S, 4> choices{S::semantic_compact, S::semantic_compact, S::direct, S::direct};
    constexpr S select(bool direct, bool native) const noexcept {
        auto selected = choices[(direct ? 2u : 0u) + (native ? 1u : 0u)];
        if (selected == S::direct && direct)
            return selected;
        if (selected == S::native_compact && native)
            return selected;
        return S::semantic_compact;
    }
};
struct SwitchAdviceReceipt {
    bool fixed_fits, compact_required;
    std::uint64_t history_budget, reserved_output;
    SwitchStrategy strategy = SwitchStrategy::direct;
    bool cold_cache_possible = false;
};
inline SwitchAdviceReceipt plan_switch(SwitchAdviceInput input, SwitchTable table,
                                       bool history_verified, bool native_available) noexcept {
    auto fixed = input.fixed_tokens == 0 ? 1 : input.fixed_tokens;
    if (input.target_budget && fixed >= input.target_budget)
        return {false, false, 0, input.reserved_output};
    bool cross = input.source_present && input.source_model != input.target_model && input.handoff;
    auto direct =
        (!cross || history_verified) && !input.incompatible && !input.budget_requires_compact;
    auto strategy = table.select(direct, native_available);
    return {true, strategy != SwitchStrategy::direct,
            input.target_budget ? input.target_budget - fixed : 0, input.reserved_output, strategy};
}
inline SwitchAdviceReceipt switch_advice(SwitchAdviceInput input) noexcept {
    return plan_switch(transfer::move(input), {}, false, false);
}
}
