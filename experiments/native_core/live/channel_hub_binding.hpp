#pragma once
#include "../channel/hub_lifecycle.hpp"

namespace portal::pal_live {
class ChannelHubLifecycle {
  using Code = ::pal::native_v1::channel::HubCode;
  using Receipt = ::pal::native_v1::channel::HubReceipt;
  ::pal::native_v1::channel::HubOwner owner_;
  const bool valid_;

public:
  explicit ChannelHubLifecycle(unsigned version) : valid_(version == 1) {}
  Receipt read() const noexcept { return valid_ ? owner_.read() : Receipt{Code::unavailable}; }
  Receipt prepare(::pal::native_v1::channel::HubPrepare value) noexcept { return valid_ ? owner_.prepare(value) : Receipt{Code::unavailable}; }
  Receipt commit(::pal::native_v1::channel::HubSettle value) noexcept { return valid_ ? owner_.commit(value) : Receipt{Code::unavailable}; }
  Receipt abort(::pal::native_v1::channel::HubSettle value) noexcept { return valid_ ? owner_.abort(value) : Receipt{Code::unavailable}; }
};
}
