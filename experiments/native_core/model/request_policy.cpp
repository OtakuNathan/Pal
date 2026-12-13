#include "request_policy.hpp"
#include <algorithm>
#include <bit>

namespace pal::native_v1::model::policy {
EffortSettingDecision resolve_effort_setting(EffortSettingInput input) noexcept {
    constexpr std::string_view vocabulary[] = {"off",  "minimal", "low", "medium",
                                               "high", "xhigh",   "max"};
    for (auto const& level : input.declared)
        if (std::ranges::find(vocabulary, level) == std::end(vocabulary) ||
            (input.allowed && std::ranges::find(*input.allowed, level) == input.allowed->end()))
            return {EffortSettingCode::invalid_declaration, {}};
    if (input.declared.empty())
        return {EffortSettingCode::ok, {}};
    auto known = [&](std::string_view level) {
        return std::ranges::find(input.declared, level) != input.declared.end();
    };
    if (known(input.persisted))
        return {EffortSettingCode::ok, std::move(input.persisted), false};
    auto effective = known(input.default_level) ? std::move(input.default_level)
                                                : std::move(input.declared.front());
    return {EffortSettingCode::ok, std::move(effective), true};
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
        level = static_cast<ir::Thinking>(std::countr_zero(input.rules.levels));
        budget.reset();
    } else if (!level) {
        if (input.configured.status == Configured::unresolved)
            return {Code::configured_level_required};
        if (input.configured.status == Configured::invalid)
            return {Code::invalid_snapshot};
        level = input.configured.level;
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
