#pragma once
#include "../control/owner_event_refs.hpp"
namespace portal::pal_live {
class OwnerEventRefs {
    ::pal::native_v1::control::OwnerEventRefs refs_;
    const bool valid_;

  public:
    explicit OwnerEventRefs(unsigned version) : valid_(version == 1) {}
    ::pal::native_v1::control::IngressClassification
    classify(::pal::native_v1::control::EventIngress value) const noexcept {
        return valid_ ? refs_.classify(std::move(value))
                      : ::pal::native_v1::control::IngressClassification{};
    }
    ::pal::native_v1::control::IngressReference
    allocate(::pal::native_v1::control::EventIngress value) noexcept {
        return valid_ ? refs_.allocate(std::move(value))
                      : ::pal::native_v1::control::IngressReference{};
    }
};
}
