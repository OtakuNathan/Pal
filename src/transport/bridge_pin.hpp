#pragma once
#include "pal_native/transfer.hpp"
#include <memory>
#if __has_include(<flux_foundry/memory/lite_ptr.h>)
#include <flux_foundry/memory/lite_ptr.h>
#else
#include <memory/lite_ptr.h>
#endif

namespace pal::native_v1::transport_detail {
// An accepted FF task and the open libuv handle must each pin the
// bridge until their callback returns. Only the loop touches live entries.
// ABI callers can use only the ingress and the published terminal index.
template <class T> class BridgePin {
    flux_foundry::lite_ptr<std::unique_ptr<T>> pin_;

  public:
    BridgePin() noexcept = default;
    explicit BridgePin(std::unique_ptr<T> state) noexcept
        : pin_(flux_foundry::in_place, transfer::move(state)) {}
    explicit operator bool() const noexcept {
        return pin_ && *pin_;
    }
    T* get() const noexcept {
        return pin_->get();
    }
    T* operator->() const noexcept {
        return get();
    }
};
}
