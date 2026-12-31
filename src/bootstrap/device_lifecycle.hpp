#pragma once
#define SM_DEF "dock_hub_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "device_mount_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::bootstrap::lifecycle {
template <class Spec, auto Initial> class Owner final {
  using S = typename Spec::State;
  S current_ = Initial;

public:
  using Event = typename Spec::Event;
  S state() const noexcept { return current_; }
  [[nodiscard]] bool apply(Event event) noexcept {
    for(auto edge : Spec::Tab::kEdges)
      if(edge.from == current_ && edge.event == event) {
        current_ = edge.to;
        return true;
      }
    return false;
  }
};
using Hub = Owner<jacquard::DockHubPhase, jacquard::DockHubPhase::State::Created>;
using State = jacquard::DeviceMountPhase::State;
using Device = Owner<jacquard::DeviceMountPhase, State::Present>;
}
