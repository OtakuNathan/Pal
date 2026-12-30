#pragma once
#include "pal_native/transfer.hpp"
#if __has_include(<flux_foundry/memory/lite_ptr.h>)
#include <flux_foundry/memory/lite_ptr.h>
#else
#include <memory/lite_ptr.h>
#endif
#include "pal_native/storage/opaque_owner.hpp"
namespace pal::native_v1 {
// An opaque pin on a lane owner. Signatures can name T before T is
// complete. Only make() needs its definition. The deleter is bound by
// the creator, so an unready consumer cannot instantiate delete on T.
// Lifetime does not grant permission to run operations off the owner lane.
template <class T> class LanePin {
    using Owner = storage::OpaqueOwner<T>;
    flux_foundry::lite_ptr<Owner const> owner_;
    explicit LanePin(Owner value) : owner_(flux_foundry::in_place, transfer::move(value)) {}

  public:
    LanePin() noexcept = default;
    template <class... Args> static LanePin make(Args... args) {
        return LanePin(storage::make_opaque<T>(transfer::move(args)...));
    }
    explicit operator bool() const noexcept {
        return bool(owner_);
    }
    T* get() const noexcept {
        return owner_ ? owner_->get() : nullptr;
    }
    T* operator->() const noexcept {
        return get();
    }
    std::size_t use_count() const noexcept {
        return owner_.use_count();
    }
    bool operator==(LanePin other) const noexcept {
        return owner_ == other.owner_;
    }
};
}
