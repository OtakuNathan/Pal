#include "../../include/pal_native/transfer.hpp"
#include "pal_native/model_service.hpp"
#include "builtin_plan.hpp"
#include <algorithm>

namespace pal::native_v1::model {
namespace {
class CommonPolicies final : public CommonStrategy {
  public:
    MarkerSelection select_markers(MarkerSelectionFacts facts) const noexcept override {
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
};
StrategyAccess policy() noexcept {
    static const CommonPolicies instance;
    CommonStrategy const* policy = &instance;
    static const auto root = lease::access::make_ro(*policy);
    return root;
}
}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::StrategyModuleV1 const*
pal_model_strategy_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr StrategyModuleV1 descriptor{module_abi, sizeof(StrategyModuleV1),
                                                 "common_strategies", policy,
                                                 assembly::binding::resolve};
    return &descriptor;
}
