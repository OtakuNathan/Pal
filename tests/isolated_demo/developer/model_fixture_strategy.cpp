#include "pal_native/model_service.hpp"
#include "../../../src/model/strategy/builtin_plan.hpp"

namespace m = pal::native_v1::model;
namespace {
// Deliberately different immutable selection rule for image-replacement tests.
// This is never packaged as a production endpoint policy.
m::MarkerSelection select_markers(m::MarkerSelectionFacts facts) noexcept {
    std::vector<m::MarkerPath> paths;
    if (facts.stable)
        paths.push_back(*facts.stable);
    return {{}, pal::native_v1::transfer::move(paths)};
}
// A private strategy ID proves that selection reaches this DSO before
// assembly. The common resolver must refuse this same configuration.
m::BindingStrategyPlan fixture_plan(m::BindingPolicyQuery facts) noexcept {
    if (facts.capabilities.is_object() && facts.capabilities.contains("compaction_strategy") &&
        facts.capabilities.at("compaction_strategy") == "fixture_semantic") {
        facts.capabilities["compaction_strategy"].get_ptr<std::string*>()->assign(
            "semantic_checkpoint");
    }
    return m::assembly::binding::resolve(pal::native_v1::transfer::move(facts));
}
m::StrategyAccess policy() noexcept {
    static constexpr auto instance = m::CommonStrategy::bind<select_markers>();
    static const auto root = lease::access::make_ro(instance);
    return root;
}
}
extern "C" [[gnu::visibility("default")]] m::StrategyModuleV1 const*
pal_model_strategy_v1() noexcept {
    static constexpr m::StrategyModuleV1 descriptor{m::module_abi, sizeof(m::StrategyModuleV1),
                                                    "fixture_strategy", policy, fixture_plan};
    return &descriptor;
}
