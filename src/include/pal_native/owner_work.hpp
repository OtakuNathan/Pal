#pragma once
#include "effects.hpp"
#include "owner_values.hpp"
namespace pal::native_v1 {
// Separate effect lane from the resident's model/tool turn. The FF owner
// uses a single joined scan/dispatch at a time while turn effects may await.
// A queued request transfers exactly one terminal; no callback on rejection.
class OwnerWorkPort {
    template <class, class> friend class ResidentSlot;
    struct Operations {
        Enqueue (*submit_owner_work)(OwnerWorkPort* self, OwnerWork work) noexcept;
        void (*discard_owner_event)(OwnerWorkPort* self, OwnerEventRef event) noexcept;
        void (*discard_timer_callback)(OwnerWorkPort* self, std::uint64_t reference) noexcept;
    };
    Operations const* const ops_;
    explicit OwnerWorkPort(Operations const* ops) noexcept : ops_(ops) {}
    template <class Slot> static constexpr Operations bind() noexcept {
        return {
            [](OwnerWorkPort* self, OwnerWork work) noexcept -> Enqueue {
                static_assert(noexcept(Slot::get(self)->submit_owner_work(transfer::move(work))));
                return Slot::get(self)->submit_owner_work(transfer::move(work));
            },
            [](OwnerWorkPort* self, OwnerEventRef event) noexcept -> void {
                static_assert(
                    noexcept(Slot::get(self)->discard_owner_event(transfer::move(event))));
                return Slot::get(self)->discard_owner_event(transfer::move(event));
            },
            [](OwnerWorkPort* self, std::uint64_t reference) noexcept -> void {
                static_assert(noexcept(Slot::get(self)->discard_timer_callback(reference)));
                return Slot::get(self)->discard_timer_callback(reference);
            },

        };
    }

  protected:
    ~OwnerWorkPort() = default;

  public:
    OwnerWorkPort(OwnerWorkPort const&) = delete;
    OwnerWorkPort& operator=(OwnerWorkPort const&) = delete;
    [[nodiscard]] lease::access::exclusive_access<OwnerWorkPort> bind_work() {
        return lease::access::make_rw(*this);
    }
    Enqueue submit_owner_work(OwnerWork work) noexcept {
        return ops_->submit_owner_work(this, transfer::move(work));
    }
    // Unissued references returned at quiescence or a failed dispatch. These
    // notifications never execute business code on the resident thread.
    void discard_owner_event(OwnerEventRef event) noexcept {
        return ops_->discard_owner_event(this, transfer::move(event));
    }
    void discard_timer_callback(std::uint64_t reference) noexcept {
        return ops_->discard_timer_callback(this, reference);
    }
};

} // namespace pal::native_v1
