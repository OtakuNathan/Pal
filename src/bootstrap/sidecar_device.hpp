#pragma once
#include "../include/pal_native/transfer.hpp"
#include "sidecar_session.hpp"
#include <semaphore>
#include <optional>

namespace pal::native_v1::bootstrap::sidecar_host {
// A physical port has exactly one attachment. Device admission and release
// run on lifecycle calls. Transfer, observation and normal deliveries post.
struct DeviceCall {
    std::string key;
    Id method{};
    std::string message{};
    std::optional<Declaration> launch{};
    transport::Socket stream{}, echo{};
    Id link{};
    Id deadline = 15000;
};
using Reply = std::optional<std::string>;
using DeviceDone = Once<Reply>;
using DevicePost = std::function<bool(DeviceCall, DeviceDone)>;
class Rendezvous final {
    mutable std::binary_semaphore ready_{0};
    mutable Reply reply_;
    using Port = lease::access::shared_access<Rendezvous const, lease::access::shared>;
    Port self_ = lease::access::make_ro<lease::access::shared>(std::as_const(*this));
    void deliver(Reply result, std::optional<Port>* loan) const noexcept {
        if (result)
            reply_.emplace(*transfer::move(result));
        // The waiting frame owns this object. Drop the sender's loan before
        // releasing it, without letting a pointer to its semaphore escape.
        loan->reset();
        ready_.release();
    }

  public:
    Reply call(DevicePost const* post, DeviceCall message) const noexcept {
        if (!(*post)(transfer::move(message),
                     DeviceDone{[wait = std::optional{self_}](Reply reply) mutable {
                         (*wait)->deliver(transfer::move(reply), &wait);
                     }}))
            return {};
        ready_.acquire();
        return std::exchange(reply_, {});
    }
};
inline Reply lifecycle_request(DevicePost const* post, DeviceCall message) noexcept {
    return Rendezvous{}.call(post, transfer::move(message));
}
}
