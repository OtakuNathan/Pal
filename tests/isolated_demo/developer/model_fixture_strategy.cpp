#include "pal_native/model_service.hpp"

namespace m = pal::native_v1::model;
namespace {
// Deliberately different immutable selection rule for image-replacement tests.
// This is never packaged as a production endpoint policy.
class StableOnly final : public m::CommonStrategy {
  public:
    m::MarkerSelection select_markers(m::MarkerSelectionFacts facts) const noexcept override {
        std::vector<m::MarkerPath> paths;
        if (facts.stable)
            paths.push_back(*facts.stable);
        return {{}, std::move(paths)};
    }
};
m::StrategyAccess policy() noexcept {
    static const StableOnly instance;
    static const auto root =
        lease::access::make_ro(static_cast<m::CommonStrategy const&>(instance));
    return root;
}
}
extern "C" [[gnu::visibility("default")]] m::StrategyModuleV1 const*
pal_model_strategy_v1() noexcept {
    static constexpr m::StrategyModuleV1 descriptor{m::module_abi, sizeof(m::StrategyModuleV1),
                                                    "fixture_strategy", policy};
    return &descriptor;
}
