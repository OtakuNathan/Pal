#pragma once
#include "../control/pending_control.hpp"
namespace portal::pal_live {
class PendingControlOwner {
    ::pal::native_v1::control::PendingControls owner_;
    const bool valid_;

  public:
    explicit PendingControlOwner(unsigned version) : valid_(version == 1) {}
    ::pal::native_v1::control::PendingReceipt
    publish(::pal::native_v1::control::PendingPublication value) {
        if (!valid_)
            return {::pal::native_v1::control::PendingCode::invalid};
        return owner_.publish(std::move(value));
    }
    ::pal::native_v1::control::PendingReceipt
    lookup(::pal::native_v1::control::PendingKey value) const {
        if (!valid_)
            return {::pal::native_v1::control::PendingCode::invalid};
        return owner_.lookup(std::move(value));
    }
    ::pal::native_v1::control::PendingReceipt
    transition(::pal::native_v1::control::PendingTransition value) {
        if (!valid_)
            return {::pal::native_v1::control::PendingCode::invalid};
        return owner_.transition(std::move(value));
    }
    ::pal::native_v1::control::RetiredControls invalidate(bool closing) {
        if (!valid_)
            return {::pal::native_v1::control::PendingCode::invalid, {}};
        return owner_.invalidate(closing);
    }
};
}
