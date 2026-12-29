#include "../../include/pal_native/transfer.hpp"
#include "pal_native/model_service.hpp"
#include "builtin_plan.hpp"
#include <algorithm>

namespace pal::native_v1::model {
namespace {
MarkerSelection select_markers(MarkerSelectionFacts facts) noexcept {
    auto anchor =
        facts.mode == CacheMarkerMode::explicit_tail
            ? (facts.continuity ? facts.continuity : facts.first)
            : (facts.continuity_active || !facts.active ? facts.continuity : facts.active);
    std::vector<MarkerPath> paths;
    paths.reserve(facts.limit);
    if (facts.stable)
        paths.push_back(*facts.stable);
    if (anchor && anchor != facts.stable)
        paths.push_back(*anchor);
    std::sort(paths.begin(), paths.end());
    auto fixed = std::ssize(paths);
    if (facts.mode == CacheMarkerMode::explicit_tail)
        for (auto it = facts.recent.rbegin();
             it != facts.recent.rend() && paths.size() < facts.limit; ++it)
            if (!std::binary_search(paths.begin(), paths.begin() + fixed, *it))
                paths.push_back(*it);
    std::sort(paths.begin(), paths.end());
    return {anchor, transfer::move(paths)};
}
BindingStrategyPlan resolve_switch_policy(BindingPolicyQuery query) noexcept {
    auto result = assembly::binding::resolve(transfer::move(query));
    using S = SwitchStrategy;
    // Rows: replay refused / admitted. Columns: native unavailable / available.
    static constexpr SwitchTable policy{
        {S::semantic_compact, S::native_compact, S::direct, S::direct}};
    std::copy(policy.choices.begin(), policy.choices.end(), result.switches.choices.begin());
    return result;
}
StrategyAccess policy() noexcept {
    static constexpr auto instance = CommonStrategy::bind<select_markers>();
    static const auto root = lease::access::make_ro(instance);
    return root;
}
}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::StrategyModuleV1 const*
pal_model_strategy_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr StrategyModuleV1 descriptor{
        module_abi, sizeof(StrategyModuleV1), "common_strategies", policy, resolve_switch_policy};
    return &descriptor;
}
