#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pal::native_v1::bootstrap {
struct PluginMembership {
  bool enabled, attached, preference_unknown, cleanup_failed;
  std::uint64_t generation;
  std::vector<std::string> suspended_by;
  std::string channel_version;
  bool third_party;
  std::string load_error{}, repaired_version{};
};
using PluginMemberships = std::map<std::string, PluginMembership>;
}
