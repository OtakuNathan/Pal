#pragma once
#include "active_message.hpp"
#include <string_view>
namespace pal::native_v1::channel {
// Immediate local text-only devices have no human authority or deferred ACK.
struct PassiveDevice {
  std::string provider, kind, binding, delivery_mode, reply_target;
  MessageAdmission (*accept)(std::string_view) noexcept = nullptr;
  [[nodiscard]] bool valid() const noexcept {
    return accept && !provider.empty() && !kind.empty() && kind != "socket" && !binding.empty() && !delivery_mode.empty() && !reply_target.empty();
  }
};
}
