#pragma once
#include "../execution/observation_receipt.hpp"
#include <lease/lease.hpp>
#include <pal_native/prompt_ir.hpp>
#include "../include/pal_native/resident_slot.hpp"
#include <string>
#include <vector>

namespace pal::native_v1::bootstrap {
// Synchronous, owner-lane transaction at a sealed tool round. A refusal
// leaves every physical input in place. No reply handle enters history.
class HumanInterjection {
    using Self = HumanInterjection;
    struct Operations {
        bool (*publish)(Self*, std::vector<std::string>) noexcept;
        bool (*observe)(Self*, std::string, execution::ObservationCapture) noexcept;
        void (*admitted)(Self*, std::string) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class ::pal::native_v1::ResidentSlot;
    explicit HumanInterjection(Operations const* ops) noexcept : ops_(ops) {}
    ~HumanInterjection() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {.publish = Box::template method<&Impl::publish>(),
                .observe = Box::template method<&Impl::observe>(),
                .admitted = Box::template method<&Impl::admitted>()};
    }

  public:
    HumanInterjection(HumanInterjection const&) = delete;
    HumanInterjection& operator=(HumanInterjection const&) = delete;
    bool publish(std::vector<std::string> messages) noexcept {
        return ops_->publish(this, transfer::move(messages));
    }
    bool observe(std::string body, execution::ObservationCapture capture) noexcept {
        return ops_->observe(this, transfer::move(body), transfer::move(capture));
    }
    void admitted(std::string id) noexcept {
        return ops_->admitted(this, transfer::move(id));
    }
    auto bind_input() {
        return lease::access::make_rw(*this);
    }
};
using InterjectionAccess = lease::access::exclusive_access<HumanInterjection>;
inline constexpr char interjection_ack[] =
    "Message added to the active conversation. Its response will be delivered there.";
}
