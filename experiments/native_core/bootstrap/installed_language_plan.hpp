#pragma once
#include "physical_language_image.hpp"
#include "runtime_root_lease.hpp"
#include "installed_review_registry.hpp"
#include "installed_owner_roster.hpp"
#include "../config/channel_provider_roster.hpp"
#include "../history/l3_inventory.hpp"
#include <filesystem>

namespace pal::native_v1::bootstrap {
struct InstalledLanguageReady {
    std::optional<LanguageComposition> language;
    InstalledOwnerRoster owners;
    std::unique_ptr<LanguagePortFactory> tool_ports{};
};
using InstalledLanguagePlan = std::variant<InstalledLanguageReady, InstalledLanguageFailure>;

// Called once under the actual resident root/package admission. Reads
// declarations only; no module import or provider effect is allowed here.
inline InstalledLanguagePlan installed_language_plan(std::string root, RuntimeRootLease const& hold,
                                                     std::unique_ptr<LanguagePortFactory> ports) {
    namespace p = config::plugins;
    if (!hold.matches(root))
        return InstalledLanguageFailure{InstalledLanguageStage::root};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database database(raw);
    if (code != SQLITE_OK)
        return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
    if ((code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr)) != SQLITE_OK)
        return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
    auto preferences = p::read_snapshot(raw, true);
    if (auto* fault = std::get_if<p::Fault>(&preferences))
        return InstalledLanguageFailure{InstalledLanguageStage::preferences, fault->sqlite_code};
    auto desired = std::get<p::Snapshot>(std::move(preferences));
    // The actual first-party owner uses its first-party preference;
    // a retained third-party bundle cannot override that desired state.
    const bool explicitly_enabled_checklist =
        std::ranges::any_of(desired.preferences, [](auto const& entry) {
            return entry.id == "checklist" && entry.enabled == true;
        });
    const bool explicitly_enabled_cache =
        std::ranges::any_of(desired.preferences, [](auto const& entry) {
            return entry.id == "cache_reminder" && entry.enabled == true;
        });
    auto plugins = p::observe_roster(root, std::move(desired));
    if (auto* fault = std::get_if<p::RosterFault>(&plugins))
        return InstalledLanguageFailure{InstalledLanguageStage::plugin_roster,
                                        static_cast<int>(fault->stage), fault->system};
    auto channels = p::observe_channel_provider_roster(root);
    if (auto* fault = std::get_if<p::RosterFault>(&channels))
        return InstalledLanguageFailure{InstalledLanguageStage::channel_roster,
                                        static_cast<int>(fault->stage), fault->system};
    std::vector<PythonProviderRegistration> channel_ports;
    for (auto& declaration : std::get<p::RuntimeChannelRoster>(channels))
        if (declaration.enabled && !declaration.channel_types.empty())
            channel_ports.push_back({std::move(declaration.id), std::move(declaration.version),
                                     std::move(declaration.native_module),
                                     std::move(declaration.channel_types)});
    auto roster = std::get<p::Roster>(std::move(plugins));
    bool checklist = false;
    for (auto const& row : roster.rows) {
        auto const& declaration = row.manifest;
        if (!row.enabled || row.removal_pending ||
            (declaration.id != "checklist" && declaration.module != "checklist"))
            continue;
        if (declaration.source != p::Source::first_party || declaration.id != "checklist" ||
            declaration.module != "checklist" || declaration.version != "1.0.0" ||
            !declaration.requires_plugins.empty() || !declaration.requires_ports.empty() ||
            !declaration.channel_types.empty() || declaration.native_memory || checklist)
            return InstalledLanguageFailure{InstalledLanguageStage::passive_declaration};
        checklist = true;
    }
    if (explicitly_enabled_checklist && !checklist)
        return InstalledLanguageFailure{InstalledLanguageStage::passive_declaration};
    auto cache = CacheControlMount::absent;
    constexpr std::array<std::string_view, 3> required_ports{"core:control", "llm:llm",
                                                             "llm:settings"};
    for (auto const& row : roster.rows) {
        auto const& declaration = row.manifest;
        if (!row.enabled || row.removal_pending ||
            (declaration.id != "cache_reminder" && declaration.module != "cache_reminder"))
            continue;
        if (declaration.source != p::Source::first_party || declaration.id != "cache_reminder" ||
            declaration.module != "cache_reminder" || declaration.version != "1.0.0" ||
            !declaration.requires_plugins.empty() ||
            !std::ranges::is_permutation(declaration.requires_ports, required_ports) ||
            !declaration.channel_types.empty() || declaration.native_memory ||
            cache != CacheControlMount::absent)
            return InstalledLanguageFailure{InstalledLanguageStage::cache_declaration};
        cache = CacheControlMount::configured;
    }
    if (explicitly_enabled_cache && cache == CacheControlMount::absent)
        return InstalledLanguageFailure{InstalledLanguageStage::cache_declaration};
    auto memory_declarations = review_declarations(roster);
    if (auto* failure = std::get_if<InstalledLanguageFailure>(&memory_declarations))
        return *failure;
    auto memory_ports =
        std::get<std::vector<ReviewProviderRegistration>>(std::move(memory_declarations));
    if ((code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr)) != SQLITE_OK)
        return InstalledLanguageFailure{InstalledLanguageStage::preferences, code};
    if ((code = sqlite3_close(database.release())) != SQLITE_OK) {
        sqlite3_close_v2(raw);
        return InstalledLanguageFailure{InstalledLanguageStage::cleanup, code};
    }
    std::optional<LanguageComposition> result;
    std::unique_ptr<LanguagePortFactory> tool_ports;
    if (!channel_ports.empty() || !memory_ports.empty()) {
        if (!ports)
            return InstalledLanguageFailure{InstalledLanguageStage::language_unavailable};
        auto registry = make_registered_language_factory(std::move(channel_ports), std::move(ports),
                                                         std::move(memory_ports));
        if (auto* denied = std::get_if<LanguageRegistryCode>(&registry))
            return InstalledLanguageFailure{InstalledLanguageStage::registry,
                                            static_cast<int>(*denied)};
        result.emplace(std::get<LanguageComposition>(std::move(registry)));
    } else if (ports) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(
                std::filesystem::path(root) / "config/native_tool_providers.json", ec) &&
            !ec) {
            tool_ports = std::move(ports);
        }
    }
    // Refuse a missing/disabled declaration before creating any domain
    // owner. The host later observes the actual binding again at mount.
    auto committed = memory::l3_inventory::providers(root, hold.directory());
    if (auto* selected = std::get_if<memory::l3_inventory::ProviderSnapshot>(&committed)) {
        if (!result || !result->review(selected->provider))
            return InstalledLanguageFailure{InstalledLanguageStage::memory_binding};
    } else if (result && !result->reviews.empty()) {
        auto* fault = std::get_if<memory::l3_inventory::Fault>(&committed);
        return InstalledLanguageFailure{InstalledLanguageStage::memory_binding,
                                        fault ? static_cast<int>(fault->stage) : -1,
                                        fault ? fault->system : 0};
    }
    return InstalledLanguageReady{std::move(result),
                                  {{declared_passive_roster(checklist)}, cache, std::move(roster)},
                                  std::move(tool_ports)};
}
}
