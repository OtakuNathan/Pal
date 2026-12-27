#pragma once
#include "dialogue_effects.hpp"
#include "tool_facet.hpp"
#include <deque>
namespace pal::native_v1::bootstrap::failure_observation {
struct Window {
    size_t count{}, degraded{};
    ir::Json reports = ir::Json::array();
};
class Owner {
    std::deque<ir::Json> reports_;
    size_t degraded_{};

  public:
    [[nodiscard]] bool record(TurnFailureEvidence);
    [[nodiscard]] Window recent() const;
};
[[nodiscard]] NativeToolSpec declaration(std::function<Window()>, std::string root);
}
