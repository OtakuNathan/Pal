#pragma once
#define SM_DEF "notification.inc"
#include <jacquard/atomic_machine.hpp>
namespace pal::native_v1::detail {
class Notification {
    using Protocol = jacquard::LaneNotification;
    Protocol::Machine signal_;

  public:
    [[nodiscard]] bool sent() const noexcept {
        return signal_.state() == Protocol::State::Sent;
    }
    [[nodiscard]] bool try_notify() noexcept {
        return bool(signal_.Notify());
    }
    void notify() noexcept {
        (void)signal_.Notify();
    }
    void reset() noexcept {
        (void)signal_.Reset();
    }
};
}
