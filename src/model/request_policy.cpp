#include "request_policy.hpp"
#include "../include/pal_native/transfer.hpp"
#include <span>
#include <algorithm>
#include <bit>

namespace pal::native_v1::model::policy {
EffortSettingDecision resolve_effort_setting(EffortSettingInput input) noexcept {
    constexpr std::string_view vocabulary[] = {"off",  "minimal", "low", "medium",
                                               "high", "xhigh",   "max"};
    for (std::string_view level : input.declared)
        if (std::ranges::find(vocabulary, level) == std::end(vocabulary) ||
            (input.allowed && std::ranges::find(*input.allowed, level) == input.allowed->end()))
            return {EffortSettingCode::invalid_declaration, {}};
    if (input.declared.empty())
        return {EffortSettingCode::ok, {}};
    auto known = [levels = std::span<std::string const>(input.declared)](std::string_view level) {
        return std::ranges::find(levels, level) != levels.end();
    };
    if (known(input.persisted))
        return {EffortSettingCode::ok, transfer::move(input).persisted, false};
    if (known(input.default_level))
        return {EffortSettingCode::ok, transfer::move(input).default_level, true};
    return {EffortSettingCode::ok, std::exchange(input.declared.front(), {}), true};
}
Decision compile(Input input) noexcept {
    constexpr auto level_count = static_cast<unsigned>(ir::Thinking::max) + 1;
    if (!input.rules.levels || (input.rules.levels >> level_count) || !input.output)
        return {Code::invalid_limits};
    auto context = input.context ? input.context : input.rules.default_context;
    if (context && !input.rules.reasoning_context)
        return {Code::unsupported_context};
    auto level = input.level;
    auto budget = input.budget;
    if (input.selection == ir::ThinkingSelection::lowest_supported) {
        level.emplace(static_cast<ir::Thinking>(std::countr_zero(input.rules.levels)));
        budget.reset();
    } else if (!level) {
        if (input.configured.status == Configured::unresolved)
            return {Code::configured_level_required};
        if (input.configured.status == Configured::invalid)
            return {Code::invalid_snapshot};
        if (input.configured.level)
            level.emplace(*input.configured.level);
        if (level && (static_cast<unsigned>(*level) >= level_count ||
                      !(input.rules.levels & (1u << static_cast<unsigned>(*level)))))
            return {Code::invalid_snapshot};
    }
    if (level && (static_cast<unsigned>(*level) >= level_count ||
                  !(input.rules.levels & (1u << static_cast<unsigned>(*level)))))
        return {Code::invalid_level};
    auto output = std::min(input.output, maximum_output_tokens);
    if (input.rules.output_limit)
        output = std::min(output, input.rules.output_limit);
    if (budget) {
        if (!input.rules.manual_budget)
            return {Code::unsupported_budget};
        if (level == ir::Thinking::off || *budget < 1024 || *budget >= output)
            return {Code::invalid_budget};
    }
    return {Code::ok, output, level, budget, context};
}
RetainedDecision compile_retained(Input input) noexcept {
    auto decision = compile(input);
    if (decision.code != Code::ok)
        return {decision, {}};
    return {decision, ir::ResolvedPolicy{decision.output, decision.level, decision.budget,
                                         ir::ThinkingSelection::configured, decision.context}};
}

}
