#pragma once
#include "pal_native/model_host_values.hpp"
#include <lease/lease.hpp>
#include "../detail/publication_slot.hpp"
namespace pal::native_v1::model {
// A detached Python command may survive its transaction. It keeps only
// the claim alive. Retirement blocks new acquisitions and returns the
// generation pin as soon as the last in-flight acquisition has copied it.
class RecoveryClaim final {
    friend class RecoveryIssuer;
    using Protocol = jacquard::PublicationSlot;
    using Slot = std::optional<RecoveryBindingRef>;
    mutable Slot slot_;
    mutable lease::access::exclusive_access<Slot, lease::access::shared> access_;
    mutable Protocol::Machine phase_;
    void release_if_idle() const noexcept {
        if (phase_.Reuse())
            access_->reset();
    }
    void retire() const noexcept {
        if (!phase_.Retire())
            std::terminate();
        release_if_idle();
    }

  public:
    explicit RecoveryClaim(RecoveryBindingRef pin)
        : slot_(std::in_place, transfer::move(pin)),
          access_(lease::access::make_rw<lease::access::shared>(slot_)) {
        if (!phase_.Open())
            std::terminate();
    }
    RecoveryBindingRef lock() const noexcept {
        if (!phase_.Read())
            return {};
        auto result = access_.borrow_ro()->value();
        if (!phase_.ReturnLive()) {
            if (!phase_.ReturnOld())
                std::terminate();
            release_if_idle();
        }
        return result;
    }
};
class RecoveryIssuer final {
    RecoveryClaimRef claim_;

  public:
    explicit RecoveryIssuer(RecoveryBindingRef pin)
        : claim_(pin ? RecoveryClaimRef::make(transfer::move(pin)) : RecoveryClaimRef{}) {}
    RecoveryIssuer(RecoveryIssuer const&) = delete;
    RecoveryIssuer& operator=(RecoveryIssuer const&) = delete;
    ~RecoveryIssuer() {
        if (claim_)
            claim_->retire();
    }
    RecoveryClaimRef issue() const noexcept {
        return claim_;
    }
};
}
