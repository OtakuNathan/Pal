#pragma once
#include "../channel/hub_directory.hpp"

namespace portal::pal_live {
class ChannelHubLifecycle {
    using Code = ::pal::native_v1::channel::HubCode;
    using Receipt = ::pal::native_v1::channel::HubReceipt;
    ::pal::native_v1::channel::HubOwner owner_;
    const bool valid_;

  public:
    explicit ChannelHubLifecycle(unsigned version) : valid_(version == 1) {}
    Receipt read() const noexcept {
        return valid_ ? owner_.read() : Receipt{Code::unavailable};
    }
    Receipt prepare(::pal::native_v1::channel::HubPrepare value) noexcept {
        return valid_ ? owner_.prepare(value) : Receipt{Code::unavailable};
    }
    Receipt commit(::pal::native_v1::channel::HubSettle value) noexcept {
        return valid_ ? owner_.commit(value) : Receipt{Code::unavailable};
    }
    Receipt abort(::pal::native_v1::channel::HubSettle value) noexcept {
        return valid_ ? owner_.abort(value) : Receipt{Code::unavailable};
    }
};
class ChannelHubDirectory {
    using Code = ::pal::native_v1::channel::HubCode;
    using Receipt = ::pal::native_v1::channel::HubDirectoryReceipt;
    using View = ::pal::native_v1::channel::HubDirectoryView;
    ::pal::native_v1::channel::HubDirectory owner_;
    const bool valid_;

  public:
    explicit ChannelHubDirectory(unsigned version) : valid_(version == 1) {}
    Receipt ensure(::pal::native_v1::channel::HubIdentity value) {
        return valid_ ? owner_.ensure(std::move(value)) : Receipt{Code::unavailable};
    }
    Receipt lookup(std::string value) const {
        return valid_ ? owner_.lookup(std::move(value)) : Receipt{Code::unavailable};
    }
    Receipt read(::pal::native_v1::channel::HubPin value) const {
        return valid_ ? owner_.read(std::move(value)) : Receipt{Code::unavailable};
    }
    View list(bool published) const {
        return valid_ ? owner_.list(published) : View{Code::unavailable};
    }
    Receipt prepare(::pal::native_v1::channel::HubDirectoryPrepare value) {
        return valid_ ? owner_.prepare(std::move(value)) : Receipt{Code::unavailable};
    }
    Receipt commit(::pal::native_v1::channel::HubDirectorySettle value) {
        return valid_ ? owner_.commit(std::move(value)) : Receipt{Code::unavailable};
    }
    Receipt abort(::pal::native_v1::channel::HubDirectorySettle value) {
        return valid_ ? owner_.abort(std::move(value)) : Receipt{Code::unavailable};
    }
    Receipt update(::pal::native_v1::channel::HubDirectoryIdentityUpdate value) {
        return valid_ ? owner_.update(std::move(value)) : Receipt{Code::unavailable};
    }
    Receipt diagnostic(::pal::native_v1::channel::HubDiagnostic value) {
        return valid_ ? owner_.diagnostic(std::move(value)) : Receipt{Code::unavailable};
    }
    Receipt recovery(::pal::native_v1::channel::HubPin value) {
        return valid_ ? owner_.recovery(std::move(value)) : Receipt{Code::unavailable};
    }
    Receipt erase(::pal::native_v1::channel::HubPin value) {
        return valid_ ? owner_.erase(std::move(value)) : Receipt{Code::unavailable};
    }
};

}
