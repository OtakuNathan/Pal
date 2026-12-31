#pragma once
#include "plugin_roster.hpp"

namespace pal::native_v1::config::plugins {
// A physical channel package is installed under channel/providers, not
// plugins. Cold admission observes declarations only; it does not import
// an entrypoint or open transport-specific configuration.
struct RuntimeChannelManifest {
  std::string id, version;
  bool enabled = true;
  std::string native_module{};
  std::vector<std::string> channel_types{};
  std::string location{};
};
using RuntimeChannelRoster = std::vector<RuntimeChannelManifest>;
using RuntimeChannelRosterResult = std::variant<RuntimeChannelRoster, RosterFault>;
[[nodiscard]] RuntimeChannelRosterResult observe_channel_provider_roster(std::filesystem::path root, Issues* issues);
[[nodiscard]] RuntimeChannelRosterResult observe_channel_provider_roster(std::filesystem::path root);
}
