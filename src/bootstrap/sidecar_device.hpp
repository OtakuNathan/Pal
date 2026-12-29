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
    // Synchronous lifecycle calls only. A single cross-thread writer is
    // handed over at admission and must be released before waking the caller.
    std::binary_semaphore ready_{0};
    struct Publication {
        std::binary_semaphore* const ready;
        Reply reply;
    } publication_{&ready_, {}};
    struct Sender {
        std::optional<lease::access::exclusive_access<Publication, lease::access::shared>> writer;
        void operator()(Reply value) noexcept {
            if (value)
                (*writer)->reply.emplace(*transfer::move(value));
            // The caller holds its semaphore until acquire returns. Only the
            // publication lease crosses the FF boundary.
            auto* ready = (*writer)->ready;
            writer.reset();
            ready->release();
        }
    };

  public:
    Reply call(DevicePost const* post, DeviceCall message) noexcept {
        DeviceDone done{Sender{lease::access::make_rw<lease::access::shared>(publication_)}};
        if (!(*post)(transfer::move(message), transfer::move(done)))
            return {};
        ready_.acquire();
        return std::exchange(publication_.reply, {});
    }
};
inline Reply lifecycle_request(DevicePost const* post, DeviceCall message) noexcept {
    return Rendezvous{}.call(post, transfer::move(message));
}
}
