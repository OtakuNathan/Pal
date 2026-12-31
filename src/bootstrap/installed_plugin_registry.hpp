#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../config/channel_provider_roster.hpp"

namespace pal::native_v1::bootstrap {
enum class InstalledLanguageStage {
  root,
  preferences,
  plugin_roster,
  channel_roster,
  dependency,
  registry,
  cleanup,
  memory_binding,
  language_unavailable,
  passive_declaration,
  cache_declaration,
  work
};
struct InstalledLanguageFailure {
  InstalledLanguageStage stage;
  int detail{}, system{};
};
using InstalledRegistryObservation = std::variant<config::plugins::Roster, InstalledLanguageFailure>;
// The actual resident holds the exact runtime/package lease until this FF
// receipt joins. This worker owns only a read-only SQLite/declaration scope.
inline InstalledRegistryObservation observe_installed_plugin_registry(std::string root) {
  namespace p = config::plugins;
  sqlite3* raw = nullptr;
  auto code = sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
  sqlite::Database database(raw);
  if(code != SQLITE_OK) return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  if(code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr); code != SQLITE_OK)
    return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  auto preferences = p::read_snapshot(raw, true);
  if(auto* fault = std::get_if<p::Fault>(&preferences)) return InstalledLanguageFailure{InstalledLanguageStage::preferences, fault->sqlite_code};
  auto roster = p::inventory(root, std::get<p::Snapshot>(transfer::move(preferences)));
  if(auto* fault = std::get_if<p::RosterFault>(&roster))
    return InstalledLanguageFailure{InstalledLanguageStage::plugin_roster, static_cast<int>(fault->stage), fault->system};
  auto result = std::get<p::Roster>(transfer::move(roster));
  auto channels = p::observe_channel_provider_roster(transfer::move(root), &result.issues);
  if(auto* fault = std::get_if<p::RosterFault>(&channels))
    return InstalledLanguageFailure{InstalledLanguageStage::channel_roster, static_cast<int>(fault->stage), fault->system};
  if(code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
    return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  if(code = sqlite3_close(database.release()); code != SQLITE_OK) {
    sqlite3_close_v2(raw);
    return InstalledLanguageFailure{InstalledLanguageStage::cleanup, code};
  }
  return result;
}
}
