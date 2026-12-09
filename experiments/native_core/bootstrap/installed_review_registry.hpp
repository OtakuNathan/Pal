#pragma once
#include "review_provider.hpp"
#include "../config/plugin_roster.hpp"
#include <set>
#include <algorithm>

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
  cache_declaration
};
struct InstalledLanguageFailure {
  InstalledLanguageStage stage;
  int detail{}, system{};
};
using ReviewDeclarations = std::variant<std::vector<ReviewProviderRegistration>, InstalledLanguageFailure>;
inline constexpr std::size_t installed_review_limit = 64;

// Cold and explicit live admission consume the same desired declaration
// projection. No imports and no physical effect in this read contract.
inline ReviewDeclarations review_declarations(config::plugins::Roster roster) {
  std::vector<ReviewProviderRegistration> result;
  std::set<std::string> providers, modules;
  for(auto& row : roster.rows) {
    if(!row.enabled || row.removal_pending || !row.manifest.native_memory) continue;
    if(!row.manifest.requires_plugins.empty() || std::ranges::any_of(row.manifest.requires_ports, [](auto const& port) { return port != "memory:memory"; }))
      return InstalledLanguageFailure{InstalledLanguageStage::dependency};
    auto declaration = std::move(*row.manifest.native_memory);
    if(result.size() >= installed_review_limit || !providers.insert(declaration.provider).second || !modules.insert(declaration.module).second)
      return InstalledLanguageFailure{InstalledLanguageStage::registry};
    result.push_back({std::move(declaration.provider), std::move(declaration.module), declaration.index_refresh, std::move(row.manifest.id),
                      std::move(row.manifest.version)});
  }
  return result;
}
// The actual resident holds the exact runtime/package lease until this FF
// receipt joins. This worker owns only a read-only SQLite/declaration scope.
inline ReviewDeclarations observe_installed_review_registry(std::string root) {
  namespace p = config::plugins;
  sqlite3* raw = nullptr;
  auto code = sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
  sqlite::Database database(raw);
  if(code != SQLITE_OK) return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  if((code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr)) != SQLITE_OK) return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  auto preferences = p::read_snapshot(raw, true);
  if(auto* fault = std::get_if<p::Fault>(&preferences)) return InstalledLanguageFailure{InstalledLanguageStage::preferences, fault->sqlite_code};
  auto roster = p::observe_roster(std::move(root), std::get<p::Snapshot>(std::move(preferences)));
  if(auto* fault = std::get_if<p::RosterFault>(&roster))
    return InstalledLanguageFailure{InstalledLanguageStage::plugin_roster, static_cast<int>(fault->stage), fault->system};
  auto result = review_declarations(std::get<p::Roster>(std::move(roster)));
  if((code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr)) != SQLITE_OK) return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  if((code = sqlite3_close(database.release())) != SQLITE_OK) {
    sqlite3_close_v2(raw);
    return InstalledLanguageFailure{InstalledLanguageStage::cleanup, code};
  }
  return result;
}
}
