#pragma once
#include "../channel/delivery_buffer.hpp"

namespace portal::pal_live {
class ChannelDeliveryBuffer {
    using Buffer = ::pal::native_v1::channel::DeliveryBuffer;
    using Code = ::pal::native_v1::channel::BufferCode;
    using Tail = ::pal::native_v1::channel::DeliveryTail;
    using View = ::pal::native_v1::channel::DeliveryView;
    using Mutation = ::pal::native_v1::channel::DeliveryMutation;
    Buffer owner_;
    bool valid_;

  public:
    ChannelDeliveryBuffer(unsigned version, ::pal::native_v1::channel::DeliveryLimits limits)
        : owner_(limits), valid_(version == 1) {}
    Tail tail() const noexcept {
        return valid_ ? owner_.tail() : Tail{Code::invalid};
    }
    View peek(::pal::native_v1::channel::DeliveryIndex index) const {
        return valid_ ? owner_.peek(index.value) : View{Code::invalid};
    }
    View snapshot() const {
        return valid_ ? owner_.snapshot() : View{Code::invalid};
    }
    Mutation append(::pal::native_v1::channel::DeliveryAppend value) {
        return valid_ ? owner_.append(std::move(value)) : Mutation{Code::invalid};
    }
    ::pal::native_v1::channel::DeliveryClaimReceipt
    claim(::pal::native_v1::channel::DeliveryRevision value) {
        return valid_ ? owner_.claim(value)
                      : ::pal::native_v1::channel::DeliveryClaimReceipt{Code::invalid};
    }
    Mutation retry(::pal::native_v1::channel::DeliveryRetry value) {
        return valid_ ? owner_.retry(value) : Mutation{Code::invalid};
    }
    ::pal::native_v1::channel::DeliveryFailureReceipt
    observe_failure(::pal::native_v1::channel::DeliveryFailureObservation value) {
        return valid_ ? owner_.observe_failure(std::move(value))
                      : ::pal::native_v1::channel::DeliveryFailureReceipt{Code::invalid};
    }
    ::pal::native_v1::channel::DeliveryFailureReceipt
    forget_failure(::pal::native_v1::channel::DeliveryFailureKey value) {
        return valid_ ? owner_.forget_failure(std::move(value))
                      : ::pal::native_v1::channel::DeliveryFailureReceipt{Code::invalid};
    }
    Mutation settle(::pal::native_v1::channel::DeliverySettlement value) {
        return valid_ ? owner_.settle(value) : Mutation{Code::invalid};
    }
    Mutation drain(::pal::native_v1::channel::DeliveryRevision value) {
        return valid_ ? owner_.drain(value) : Mutation{Code::invalid};
    }
    Mutation pop(::pal::native_v1::channel::DeliveryPop value) {
        return valid_ ? owner_.pop(value) : Mutation{Code::invalid};
    }
    Mutation discard_streams(::pal::native_v1::channel::DeliveryDiscard value) {
        return valid_ ? owner_.discard_streams(std::move(value)) : Mutation{Code::invalid};
    }
    Mutation reset_pressure(::pal::native_v1::channel::DeliveryRevision revision) noexcept {
        return valid_ ? owner_.reset_pressure(revision.value) : Mutation{Code::invalid};
    }
};
}
