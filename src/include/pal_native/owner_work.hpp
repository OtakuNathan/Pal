#pragma once
#include "effects.hpp"
#include "owner_values.hpp"
namespace pal::native_v1 {
// Separate effect lane from the resident's model/tool turn. The FF owner
// uses a single joined scan/dispatch at a time while turn effects may await.
// A queued request transfers exactly one terminal; no callback on rejection.
class OwnerWorkPort {
  public:
    [[nodiscard]] lease::access::exclusive_access<OwnerWorkPort> bind_work() {
        return lease::access::make_rw(*this);
    }
    virtual Enqueue submit_owner_work(OwnerWork) noexcept = 0;
    // Unissued references returned at quiescence or a failed dispatch. These
    // notifications never execute business code on the resident thread.
    virtual void discard_owner_event(OwnerEventRef) noexcept = 0;
    virtual void discard_timer_callback(std::uint64_t reference) noexcept = 0;
    virtual ~OwnerWorkPort() = default;
};

} // namespace pal::native_v1
