#pragma once
#include "endpoint_configuration.hpp"
#include "local_endpoint.hpp"
#include "../config/plugin_roster.hpp"
#include "../config/channel_provider_roster.hpp"
#include <set>
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::channel {
using InstalledChannelRoster = lease::access::shared_access<config::plugins::Roster const>;
// Only exact active declarations can mount. This cold read is performed
// under the retained runtime-root lease before opening the dialog graph.
// The generic roster carries no unrelated provider-private bindings.
[[nodiscard]] inline LocalSelection
configured_local_endpoint(std::string root, std::vector<ExternalChannelKind> external,
                          ExternalProviderSource source,
                          std::optional<InstalledChannelRoster> installed) {
    using C = LocalSelectionCode;
    std::set<std::string> kinds;
    for (auto entry = external.cbegin(); entry != external.cend(); ++entry)
        if (entry->kind == "socket" || entry->kind == "null" ||
            !configuration::valid_identity(entry->kind) ||
            !configuration::valid_identity(entry->provider) || !kinds.insert(entry->kind).second ||
            (source == ExternalProviderSource::declared_manifest && entry->version.empty()))
            return LocalSelectionFailure{C::unsupported};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2((root + "/pal.sqlite3").c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return LocalSelectionFailure{C::storage, code};
    if (code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return LocalSelectionFailure{C::storage, code};
    auto inventory = configuration::read(raw);
    if (auto* failure = std::get_if<configuration::Fault>(&inventory))
        return LocalSelectionFailure{C::storage, failure->sqlite_code};
    auto rows = std::get<configuration::Inventory>(transfer::move(inventory));
    ConfiguredChannelPlan selected;
    std::optional<bool> sink_enabled;
    namespace plugins = config::plugins;
    bool default_sink = false;
    NullSinkDeclaration sink{"null"};
    if (installed) {
        const auto count = (*installed)->rows.size();
        for (std::size_t i = 0; i < count; ++i) {
            if ((*installed)->rows[i].manifest.id != "null_channel" &&
                (*installed)->rows[i].manifest.module != "null_channel" &&
                !(*installed)->rows[i].manifest.provides_channel("null"))
                continue;
            // Keep an owned declaration for the SQL preference read. No iterators
            // or addresses into the installed roster escape its read lease.
            const auto item = (*installed)->rows[i];
            auto* plugin = &item.manifest;
            if (plugin->source != plugins::Source::first_party || plugin->id != "null_channel" ||
                plugin->module != "null_channel" || plugin->version != "1.0.0" ||
                plugin->channel_types.size() != 1 || plugin->channel_types.front() != "null" ||
                !plugin->requires_plugins.empty() || plugin->requires_ports.size() != 1 ||
                plugin->requires_ports.front() != "channel:provider_manager" ||
                plugin->native_memory)
                return LocalSelectionFailure{C::provider_manifest};
            auto preference = plugins::first_party_preference(raw, plugin->id);
            if (auto* failure = std::get_if<plugins::Fault>(&preference))
                return LocalSelectionFailure{C::storage, failure->sqlite_code};
            sink_enabled.emplace(!item.removal_pending &&
                                 std::get<plugins::Preference>(preference)
                                     .enabled.value_or(plugin->enabled_default));
            if (*sink_enabled != (item.enabled && !item.removal_pending))
                return LocalSelectionFailure{C::provider_registration};
            if (item.removal_pending)
                continue;
            sink.installed_version.assign(plugin->version);
            sink.enabled = *sink_enabled;
            sink.default_enabled = plugin->enabled_default;
            // A persisted declaration, including a detached or disabled one, always wins.
            // Never alias a different endpoint occupying the reserved identity.
            default_sink = true;
            for (auto endpoint_it = (rows).begin(); endpoint_it != (rows).end(); ++endpoint_it) {
                auto* endpoint = &*endpoint_it;
                if (endpoint->id == "null" && endpoint->kind != "null")
                    return LocalSelectionFailure{C::binding};
                if (endpoint->kind == "null")
                    default_sink = false;
            }
        }
    }
    std::optional<plugins::Roster> roster;
    std::optional<plugins::RuntimeChannelRoster> provider_roster;
    std::set<std::string> bindings, disabled_providers;
    for (auto row : transfer::Drain{transfer::move(rows)}) {
        const bool dormant = !row.enabled || row.detached;
        auto adapter = std::ranges::find(external, row.kind, &ExternalChannelKind::kind);
        if (dormant && !(installed && row.kind == "socket") &&
            !(row.kind == "null" && !sink.installed_version.empty()) &&
            (source != ExternalProviderSource::declared_manifest || adapter == external.end() ||
             adapter->module != "pal.channel.native_installed_provider"))
            continue;
        if (row.kind != "socket" && row.kind != "null") {
            bool enabled = true;
            if (source == ExternalProviderSource::declared_manifest) {
                if (!roster) {
                    // Observe the plugin preferences in the exact same SQLite
                    // snapshot as the endpoint inventory. The retained root lease
                    // includes the package lock, so the manifest roster cannot be
                    // replaced by another Pal owner during selection.
                    auto preferences = plugins::read_snapshot(raw, true);
                    if (auto* fault = std::get_if<plugins::Fault>(&preferences))
                        return LocalSelectionFailure{C::storage, fault->sqlite_code,
                                                     static_cast<int>(fault->stage)};
                    auto* snapshot = &std::get<plugins::Snapshot>(preferences);
                    for (auto bundle = snapshot->bundles.cbegin();
                         bundle != snapshot->bundles.cend(); ++bundle)
                        if (!bundle->enabled)
                            disabled_providers.insert(bundle->id);
                    auto observed = plugins::observe_roster(
                        root, std::get<plugins::Snapshot>(transfer::move(preferences)));
                    if (auto* fault = std::get_if<plugins::RosterFault>(&observed))
                        return LocalSelectionFailure{C::provider_manifest, 0,
                                                     static_cast<int>(fault->stage), fault->system};
                    roster.emplace(std::get<plugins::Roster>(transfer::move(observed)));
                    auto physical = plugins::observe_channel_provider_roster(root);
                    if (auto* fault = std::get_if<plugins::RosterFault>(&physical))
                        return LocalSelectionFailure{C::provider_manifest, 0,
                                                     static_cast<int>(fault->stage), fault->system};
                    provider_roster.emplace(
                        std::get<plugins::RuntimeChannelRoster>(transfer::move(physical)));
                }
                // A disabled or pending-removal provider stays unmounted even if
                // a factory exists. Conflicting declarations are not resolved by
                // arbitrary iteration order, including disabled declarations.
                plugins::RosterRow const* claimant = nullptr;
                for (auto item = roster->rows.begin(); item != roster->rows.end(); ++item) {
                    if (!item->manifest.provides_channel(row.kind))
                        continue;
                    if (claimant)
                        return LocalSelectionFailure{C::ambiguous};
                    claimant = &*item;
                }
                plugins::RuntimeChannelManifest const* physical = nullptr;
                for (auto item = provider_roster->begin(); item != provider_roster->end(); ++item) {
                    if (std::ranges::find(item->channel_types, row.kind) ==
                        item->channel_types.end())
                        continue;
                    if (physical || claimant)
                        return LocalSelectionFailure{C::ambiguous};
                    physical = &*item;
                }
                if (physical) {
                    if (std::ranges::find(roster->rows, physical->id,
                                          &plugins::RosterRow::identity) != roster->rows.end())
                        return LocalSelectionFailure{C::ambiguous};
                    // The selected adapter must match the installed provider's
                    // exact Native contract, not an arbitrary same-kind module.
                    if (!physical->enabled) {
                        ++selected.unmounted;
                        continue;
                    }
                    if (adapter == external.end() || adapter->provider != physical->id ||
                        adapter->version != physical->version ||
                        adapter->module != physical->native_module)
                        return LocalSelectionFailure{C::provider_registration};
                    if (disabled_providers.contains(physical->id)) {
                        ++selected.unmounted;
                        if (physical->native_module != "pal.channel.native_installed_provider")
                            continue;
                        enabled = false;
                    }
                } else {
                    if (!claimant)
                        return LocalSelectionFailure{
                            adapter == external.end() ? C::unsupported : C::provider_manifest};
                    if (!claimant->enabled || claimant->removal_pending) {
                        ++selected.unmounted;
                        continue;
                    }
                    if (adapter == external.end() || adapter->provider != claimant->manifest.id ||
                        adapter->version != claimant->manifest.version)
                        return LocalSelectionFailure{C::provider_registration};
                    // This common graph currently mounts standalone physical channel
                    // facets, not a general plugin dependency/service graph. Do not
                    // silently grant declared plugin or port dependencies.
                    if (!claimant->manifest.requires_plugins.empty() ||
                        !claimant->manifest.requires_ports.empty())
                        return LocalSelectionFailure{C::provider_dependency};
                }
            }
            if (adapter == external.end())
                return LocalSelectionFailure{C::unsupported};
            if (selected.sockets.size() + selected.sinks.size() + selected.external.size() ==
                max_local_endpoints)
                return LocalSelectionFailure{C::ambiguous};
            // The generic owner does not materialize private binding or credentials.
            selected.external.push_back({std::exchange(row.id, {}), std::exchange(row.kind, {}),
                                         adapter->provider, adapter->version, enabled, row.enabled,
                                         row.detached});
            continue;
        }
        if (row.kind == "null") {
            if (!selected.sinks.empty())
                return LocalSelectionFailure{C::ambiguous};
            // The built-in provider's declared default is enabled. Read the
            // existing exact first-party preference in this same transaction.
            if (!sink_enabled.has_value()) {
                auto preference = config::plugins::first_party_preference(raw, "null_channel");
                if (auto* failure = std::get_if<config::plugins::Fault>(&preference))
                    return LocalSelectionFailure{C::storage, failure->sqlite_code};
                sink_enabled.emplace(
                    std::get<config::plugins::Preference>(transfer::move(preference))
                        .enabled.value_or(true));
            }
            if (!*sink_enabled) {
                ++selected.unmounted;
                if (sink.installed_version.empty())
                    continue;
            }
        }
        if (selected.sockets.size() + selected.sinks.size() + selected.external.size() ==
            max_local_endpoints)
            return LocalSelectionFailure{C::ambiguous};
        sqlite3_stmt* statement = nullptr;
        code = sqlite3_prepare_v2(raw,
                                  "SELECT binding_key FROM channel_endpoints WHERE endpoint_id=?1",
                                  -1, &statement, nullptr);
        sqlite::Statement query(statement);
        if (code != SQLITE_OK)
            return LocalSelectionFailure{C::storage, code};
        if (code = sqlite::bind_text(statement, 1, row.id); code != SQLITE_OK)
            return LocalSelectionFailure{C::storage, code};
        if (code = sqlite3_step(statement); code != SQLITE_ROW)
            return LocalSelectionFailure{C::storage, code};
        auto binding = sqlite::column_text(statement, 0);
        if (!binding.valid || !binding.value)
            return LocalSelectionFailure{C::binding};
        if (row.kind == "socket") {
            if (!local_binding(root, *binding.value))
                return LocalSelectionFailure{C::binding};
            if (!bindings.insert(*binding.value).second)
                return LocalSelectionFailure{C::ambiguous};
        }
        if (row.kind == "null" && *binding.value != "/dev/null")
            return LocalSelectionFailure{C::binding};
        if (code = sqlite3_step(statement); code != SQLITE_DONE)
            return LocalSelectionFailure{C::storage, code};
        if (code = sqlite3_finalize(query.release()); code != SQLITE_OK)
            return LocalSelectionFailure{C::storage, code};
        if (row.kind == "socket")
            selected.sockets.push_back({root, std::exchange(row.id, {}),
                                        *transfer::move(binding).value, 0, row.enabled,
                                        row.detached});
        else {
            selected.sinks.push_back({std::exchange(row.id, {}), sink.installed_version,
                                      sink.enabled, sink.default_enabled, row.enabled,
                                      row.detached});
        }
    }
    if (default_sink) {
        if (selected.sockets.size() + selected.external.size() >= max_local_endpoints)
            return LocalSelectionFailure{C::ambiguous};
        if (!sink.enabled)
            ++selected.unmounted;
        selected.sinks.push_back(transfer::move(sink));
    }
    if (std::ranges::none_of(selected.sockets, &LocalSocketDeclaration::opens) &&
        std::ranges::none_of(selected.external, &ExternalChannelDeclaration::opens))
        return LocalSelectionFailure{C::missing};
    if (code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return LocalSelectionFailure{C::storage, code};
    auto* closing = db.release();
    if (code = sqlite3_close(closing); code != SQLITE_OK) {
        sqlite3_close_v2(closing);
        return LocalSelectionFailure{C::storage, code};
    }
    return selected;
}
}
