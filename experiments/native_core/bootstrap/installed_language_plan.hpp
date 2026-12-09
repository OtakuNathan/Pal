#pragma once
#include "physical_language_image.hpp"
#include "runtime_root_lease.hpp"
#include "../config/channel_provider_roster.hpp"
#include "../history/l3_inventory.hpp"

namespace pal::native_v1::bootstrap {
enum class InstalledLanguageStage { root, preferences, plugin_roster, channel_roster, dependency, registry, cleanup, memory_binding };
struct InstalledLanguageFailure {
  InstalledLanguageStage stage;
  int detail{}, system{};
};
using InstalledLanguagePlan = std::variant<std::monostate, LanguageComposition, InstalledLanguageFailure>;

// Called once under the actual resident root/package admission. Reads
// declarations only; no module import or provider effect is allowed here.
inline InstalledLanguagePlan installed_language_plan(std::string root, RuntimeRootLease const& hold, std::unique_ptr<LanguagePortFactory> ports) {
  namespace p = config::plugins;
  if(!ports || !hold.matches(root)) return InstalledLanguageFailure{InstalledLanguageStage::root};
  sqlite3* raw = nullptr;
  auto code = sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
  sqlite::Database database(raw);
  if(code != SQLITE_OK) return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  if((code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr)) != SQLITE_OK) return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  auto preferences = p::read_snapshot(raw, true);
  if(auto* fault = std::get_if<p::Fault>(&preferences)) return InstalledLanguageFailure{InstalledLanguageStage::preferences, fault->sqlite_code};
  auto plugins = p::observe_roster(root, std::get<p::Snapshot>(std::move(preferences)));
  if(auto* fault = std::get_if<p::RosterFault>(&plugins))
    return InstalledLanguageFailure{InstalledLanguageStage::plugin_roster, static_cast<int>(fault->stage), fault->system};
  auto channels = p::observe_channel_provider_roster(root);
  if(auto* fault = std::get_if<p::RosterFault>(&channels))
    return InstalledLanguageFailure{InstalledLanguageStage::channel_roster, static_cast<int>(fault->stage), fault->system};
  std::vector<PythonProviderRegistration> channel_ports;
  std::vector<ReviewProviderRegistration> memory_ports;
  for(auto& declaration : std::get<p::RuntimeChannelRoster>(channels))
    if(declaration.enabled && !declaration.channel_types.empty())
      channel_ports.push_back(
          {std::move(declaration.id), std::move(declaration.version), std::move(declaration.native_module), std::move(declaration.channel_types)});
  for(auto& row : std::get<p::Roster>(plugins).rows) {
    if(!row.enabled || row.removal_pending || !row.manifest.native_memory) continue;
    // This contribution has only the already implemented Memory physical
    // facet. No other plugin dependency is implicitly mounted.
    if(!row.manifest.requires_plugins.empty() || std::ranges::any_of(row.manifest.requires_ports, [](auto const& port) { return port != "memory:memory"; }))
      return InstalledLanguageFailure{InstalledLanguageStage::dependency};
    auto declaration = std::move(*row.manifest.native_memory);
    memory_ports.push_back({std::move(declaration.provider), std::move(declaration.module), declaration.index_refresh});
  }
  if((code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr)) != SQLITE_OK) return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
  if((code = sqlite3_close(database.release())) != SQLITE_OK) {
    sqlite3_close_v2(raw);
    return InstalledLanguageFailure{InstalledLanguageStage::cleanup, code};
  }
  std::optional<LanguageComposition> result;
  if(!channel_ports.empty() || !memory_ports.empty()) {
    auto registry = make_registered_language_factory(std::move(channel_ports), std::move(ports), std::move(memory_ports));
    if(auto* denied = std::get_if<LanguageRegistryCode>(&registry))
      return InstalledLanguageFailure{InstalledLanguageStage::registry, static_cast<int>(*denied)};
    result.emplace(std::get<LanguageComposition>(std::move(registry)));
  }
  // Refuse a missing/disabled declaration before creating any domain
  // owner. The host later observes the actual binding again at mount.
  auto committed = memory::l3_inventory::providers(root, hold.directory());
  if(auto* selected = std::get_if<memory::l3_inventory::ProviderSnapshot>(&committed)) {
    if(!result || !result->review(selected->provider)) return InstalledLanguageFailure{InstalledLanguageStage::memory_binding};
  } else if(result && !result->reviews.empty()) {
    auto* fault = std::get_if<memory::l3_inventory::Fault>(&committed);
    return InstalledLanguageFailure{InstalledLanguageStage::memory_binding, fault ? static_cast<int>(fault->stage) : -1, fault ? fault->system : 0};
  }
  if(!result) return std::monostate{};
  return std::move(*result);
}
}
