#pragma once
#include "../execution/observation_receipt.hpp"
#include <lease/lease.hpp>
#include <pal_native/prompt_ir.hpp>
#include "../include/pal_native/resident_slot.hpp"
#include <string>
#include <vector>

namespace pal::native_v1::bootstrap {
// Only these detached identifiers may survive the budget preflight.
struct InterjectionKey {
  std::uint64_t source, token;
  std::string request;
  bool operator==(InterjectionKey other) const noexcept {return source == other.source && token == other.token && request == other.request;}
};
using InterjectionKeys = std::vector<InterjectionKey>;
struct InputAdmission { std::string request, endpoint; };
// Synchronous, owner-lane transaction at a sealed tool round. A refusal
// leaves every physical input in place. No reply handle enters history.
class HumanInterjection {
  using Self = HumanInterjection;
  struct Operations {
    InterjectionKeys (*expected)(Self*) noexcept;
    bool (*publish)(Self*, std::vector<std::string>,InterjectionKeys) noexcept;
    bool (*observe)(Self*, std::string, execution::ObservationCapture, std::string) noexcept;
    void (*admitted)(Self*, InputAdmission) noexcept;
  };
  Operations const* const ops_;
  template <class, class> friend class ::pal::native_v1::ResidentSlot;
  explicit HumanInterjection(Operations const* ops) noexcept : ops_(ops) {}
  ~HumanInterjection() = default;
  template <class Box> static consteval Operations bind() {
    using Impl = typename Box::Target;
    return {.expected=Box::template method<&Impl::expected>(),.publish = Box::template method<&Impl::publish>(),
            .observe = Box::template method<&Impl::observe>(),
            .admitted = Box::template method<&Impl::admitted>()};
  }

public:
  HumanInterjection(HumanInterjection const&) = delete;
  HumanInterjection& operator=(HumanInterjection const&) = delete;
  InterjectionKeys expected() noexcept { return ops_->expected(this); }
  bool publish(std::vector<std::string> messages, InterjectionKeys keys) noexcept { return ops_->publish(this, transfer::move(messages),transfer::move(keys)); }
  bool observe(std::string body, execution::ObservationCapture capture, std::string id) noexcept {
    return ops_->observe(this, transfer::move(body), transfer::move(capture), transfer::move(id));
  }
  void admitted(InputAdmission id) noexcept { return ops_->admitted(this, transfer::move(id)); }
  auto bind_input() { return lease::access::make_rw(*this); }
};
using InterjectionAccess = lease::access::exclusive_access<HumanInterjection>;
inline constexpr char interjection_ack[] = "Message added to the active conversation. Its response will be delivered there.";
}
