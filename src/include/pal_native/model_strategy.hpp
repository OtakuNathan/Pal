#pragma once
#include "pal_native/model_binding_policy.hpp"
#include <lease/lease.hpp>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace pal::native_v1::model {
// Shape-neutral coordinates; the codec alone resolves them to wire sites.
enum class CacheMarkerMode : std::uint8_t { explicit_tail, hybrid };
enum class CacheMarkerLane : std::uint8_t { content, output };
struct MarkerPath {
    std::size_t item;
    CacheMarkerLane lane;
    std::size_t block;
    friend auto operator<=>(MarkerPath, MarkerPath) = default;
};
struct MarkerSelectionFacts {
    CacheMarkerMode mode;
    std::size_t limit;
    std::optional<MarkerPath> stable, first, active, continuity;
    bool continuity_active;
    // Ascending, duplicate-free, bounded by the validated lookup limit.
    std::vector<MarkerPath> recent;
};
struct MarkerSelection {
    std::optional<MarkerPath> anchor;
    std::vector<MarkerPath> paths;
};
// Immutable owner-lane policy capability. Registry image pins outlive
// every service, projection and invocation that borrows this capability.
class CommonStrategy final {
    using Select = MarkerSelection (*)(MarkerSelectionFacts) noexcept;
    explicit constexpr CommonStrategy(Select select) noexcept : select_markers(select) {}

  public:
    Select const select_markers;
    template <Select Fn> static consteval CommonStrategy bind() noexcept {
        static_assert(Fn != nullptr);
        return CommonStrategy(Fn);
    }
};
using StrategyAccess = lease::access::shared_access<CommonStrategy const>;
struct StrategyModuleV1 {
    std::uint32_t version;
    std::size_t size;
    char const* identity;
    StrategyAccess (*policy)() noexcept;
    BindingStrategyPlan (*resolve)(BindingPolicyQuery) noexcept;
};
using StrategyEntry = StrategyModuleV1 const* (*)() noexcept;
}
