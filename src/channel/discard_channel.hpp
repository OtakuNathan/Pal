#pragma once
#include "passive_device.hpp"
#include "pal_native/utf8_validate.hpp"
#include <string_view>

namespace pal::native_v1::channel {
namespace discard {
inline constexpr char provider[] = "null_channel", kind[] = "null", binding[] = "/dev/null";
inline MessageAdmission accept(std::string_view text) noexcept {
  if(text.empty() || text.size() > 16 * 1024 * 1024 || text.find('\0') != text.npos || !utf8::valid_utf8(text)) return MessageAdmission::invalid;
  return MessageAdmission::accepted;
}
inline PassiveDevice device() { return {provider, kind, binding, "discard", R"({"sink":"null"})", accept}; }
}
}
