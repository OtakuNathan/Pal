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
// A peer can refuse an operation on a perfectly healthy attachment. Preserve
// the distinction across the owner-loop handoff so cleanup can be cooperative.
struct Unavailable {};
struct Declined {
  sidecar::Receipt receipt;
};
using Reply = std::variant<Unavailable, transport::Trouble, Declined, std::string>;
using DeviceDone = Once<Reply>;
using DevicePost = std::function<bool(DeviceCall, DeviceDone)>;
class Rendezvous final {
  // Synchronous lifecycle calls only. A single cross-thread writer is
  // handed over at admission and must be released before waking the caller.
  std::binary_semaphore ready_{0};
  struct Publication {
    std::binary_semaphore* const ready;
    std::optional<Reply> reply;
  } publication_{&ready_, {}};
  struct Sender {
    std::optional<lease::access::exclusive_access<Publication, lease::access::shared>> writer;
    void operator()(Reply value) noexcept {
      (*writer)->reply.emplace(transfer::move(value));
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
    if(!(*post)(transfer::move(message), transfer::move(done))) return {};
    ready_.acquire();
    return std::exchange(publication_.reply, {}).value();
  }
};
inline Reply lifecycle_exchange(DevicePost const* post, DeviceCall message) noexcept { return Rendezvous{}.call(post, transfer::move(message)); }
// Read-only projections and simple status checks only consume accepted bodies.
inline std::optional<std::string> lifecycle_request(DevicePost const* post, DeviceCall message) noexcept {
  auto result = lifecycle_exchange(post, transfer::move(message));
  if(auto* body = std::get_if<std::string>(&result)) return std::exchange(*body, {});
  return {};
}
}
