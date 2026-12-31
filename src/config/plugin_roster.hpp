#pragma once
#include <string_view>
#include <utility>
#include <algorithm>
#include "plugin_preferences.hpp"
#include <filesystem>

namespace pal::native_v1::config::plugins {
enum class Source { first_party, third_party };
enum class RosterStage { directory, file, syntax, declaration, duplicate, removal_record, dependency_cycle, preferences, unsupported, descriptor };
struct RosterFault {
  RosterStage stage;
  Source source{};
  std::string identity{}; // typed identity only, never source text or an entrypoint
  int system{};
  std::uint32_t line{}, column{};
};
struct Issue {
  std::string location;
  RosterFault fault;
  bool channel{};
  std::string selector() const { return "@" + location; }
};
using Issues = std::vector<Issue>;
struct NativeMemoryManifest {
  std::string provider, module;
  bool index_refresh = false;
};
struct ManifestFacts {
  Source source;
  std::string id, module, version;
  bool enabled_default = true;
  std::vector<std::string> requires_plugins{}, requires_ports{}, channel_types{};
  std::optional<NativeMemoryManifest> native_memory{};
  std::vector<std::string> interfaces{};
  [[nodiscard]] bool offers(std::string_view interface) const noexcept { return std::ranges::find(interfaces, interface) != interfaces.end(); }
  // No resource grants beyond these are available to ordinary services.
  [[nodiscard]] bool ordinary_service() const noexcept {
    return source == Source::first_party && id == module && channel_types.empty() && interfaces.empty() && !native_memory &&
           (requires_ports.empty() || (requires_ports.size() == 1 && requires_ports.front() == "core:control"));
  }
  [[nodiscard]] bool provides_channel(std::string_view kind) const noexcept { return std::ranges::find(channel_types, kind) != channel_types.end(); }
};
enum class EnabledSource { manifest_default, first_party_preference, installed_preference, retained_preference };
struct RosterRow {
  ManifestFacts manifest;
  bool enabled{}, removal_pending{};
  EnabledSource enabled_source{};
  std::string_view identity() const noexcept { return manifest.id; }
  auto source_identity() const noexcept { return std::pair{manifest.source, identity()}; }
};
struct MissingDependency {
  std::string plugin, dependency;
};
struct Roster {
  std::vector<RosterRow> rows;
  // Detached dependency observation, not an activation or import schedule.
  std::vector<std::string> dependency_order;
  std::vector<MissingDependency> missing;
  std::vector<std::string> persisted_without_manifest;
  Issues issues{};
};
using RosterResult = std::variant<Roster, RosterFault>;
[[nodiscard]] RosterResult inventory(std::filesystem::path root, Snapshot preferences);
[[nodiscard]] RosterResult observe_roster(std::filesystem::path root, Snapshot preferences);
}
