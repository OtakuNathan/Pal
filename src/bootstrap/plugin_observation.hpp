#pragma once
#include "../include/pal_native/static_flow.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "observation_tool.hpp"
#include "plugin_membership.hpp"
#include "../config/plugin_roster.hpp"
#include "../config/package_inventory.hpp"
#include <pal_native/text_trim.hpp>
namespace pal::native_v1::bootstrap::plugin_observation {
struct Snapshot {
    config::plugins::Roster roster;
    PluginMemberships live;
    std::string scan_status = "startup";
    ir::Json scan_errors = ir::Json::array();
};
using Observe = std::function<std::optional<Snapshot>()>;
enum class Query { list, inspect };
inline ObservationPayload render(Snapshot data, Query query, std::string name,
                                 std::string timestamp, std::string root) {
    namespace p = config::plugins;
    // Only a mounted channel may contribute a provider missing from the tool manifest roster.
    for (auto member = data.live.cbegin(); member != data.live.cend(); ++member) {
        auto id = member->first;
        if (std::ranges::find(data.roster.rows, id, &p::RosterRow::identity) !=
            data.roster.rows.end())
            continue;
        auto const* m = &member->second;
        if (m->channel_version.empty())
            return Fault{FaultKind::stale, Extent::not_applied, "plugin declaration missing"};
        p::ManifestFacts facts{};
        facts.id.assign(transfer::move(id));
        facts.version.assign(m->channel_version);
        facts.source = m->third_party ? p::Source::third_party : p::Source::first_party;
        data.roster.rows.push_back({transfer::move(facts), m->enabled});
    }
    std::ranges::sort(data.roster.rows, {}, &p::RosterRow::source_identity);
    ir::Json items = ir::Json::array(), missing = ir::Json::object(), detail;
    std::size_t first = 0, attached = 0, enabled = 0, cleanup = 0, generations = 0;
    for (auto row = data.roster.rows.begin(); row != data.roster.rows.end(); ++row) {
        auto* m = &row->manifest;
        bool builtin = m->source == p::Source::first_party;
        first += builtin;
        auto member = data.live.find(m->id);
        bool known = member != data.live.end();
        bool mounted = known && member->second.attached;
        bool failed = known && member->second.cleanup_failed;
        bool uncertain = known && member->second.preference_unknown;
        bool preference = known ? member->second.enabled : row->enabled;
        auto revision = known ? member->second.generation : 0;
        attached += mounted;
        enabled += preference && !uncertain;
        cleanup += failed;
        generations += revision != 0;
        if (uncertain)
            wire_json::put(&missing, m->id + ".enabled", "preference_write_unconfirmed");
        if (!name.empty() && name != m->id)
            continue;
        auto state = failed        ? "cleanup_failed"
                     : mounted     ? "attached"
                     : uncertain   ? "unknown"
                     : !preference ? "disabled"
                     : known       ? "detached"
                                   : "discovered";
        ir::Json item = {{"plugin_id", m->id},
                         {"name", m->id},
                         {"module_id", m->module.empty() ? ir::Json(nullptr) : ir::Json(m->module)},
                         {"source", builtin ? "first_party" : "third_party"},
                         {"version", m->version},
                         {"enabled", uncertain ? ir::Json(nullptr) : ir::Json(preference)},
                         {"attached", mounted},
                         {"lifecycle_state", state},
                         {"generation", revision},
                         {"cleanup_pending", failed}};
        if (!name.empty()) {
            std::vector<std::string> blocked;
            for (auto dep = m->requires_plugins.cbegin(); dep != m->requires_plugins.cend();
                 ++dep) {
                auto it = data.live.find(*dep);
                if (it == data.live.end() || !it->second.attached || it->second.cleanup_failed)
                    blocked.push_back(*dep);
            }
            wire_json::put(&item, "requires_plugins", std::exchange(m->requires_plugins, {}));
            wire_json::put(&item, "requires_ports", std::exchange(m->requires_ports, {}));
            wire_json::put(&item, "blocked_by", transfer::move(blocked));
            wire_json::put(&item, "suspended_by",
                           known ? ir::Json(member->second.suspended_by) : ir::Json::array());
            wire_json::put(&item, "removal_pending", row->removal_pending);
            wire_json::put(&item, "last_load_status", state);
            wire_json::put(&item, "preference_unknown", uncertain);
            wire_json::put(
                &item, "cleanup_errors",
                failed ? ir::Json::array({"plugin cleanup failed; inspect resident diagnostics"})
                       : ir::Json::array());
            namespace packages = config::packages;
            auto kind = builtin ? packages::Kind::builtin
                        : known && !member->second.channel_version.empty()
                            ? packages::Kind::provider
                            : packages::Kind::plugin;
            auto installation =
                packages::inspect(transfer::move(root), packages::Record{kind, m->id});
            if (auto* failed = std::get_if<packages::Failure>(&installation)) {
                wire_json::put(&item, "installation",
                               {{"status", "unavailable"},
                                {"reason", failed->diagnostic},
                                {"system", failed->system}});
                wire_json::put(&missing, "installation", failed->diagnostic);
            } else {
                wire_json::put(&item, "installation",
                               std::get<ir::Json>(transfer::move(installation)));
                if (!item["installation"]["errors"].empty())
                    wire_json::put(&missing, "installation", "package record read failed");
            }
            wire_json::put(&missing, "config_keys", "private_configuration_not_observed");
            wire_json::replace(&detail, transfer::move(item));
            break;
        }
        if (query == Query::list)
            items.push_back(transfer::move(item));
    }
    if (!name.empty() && detail.is_null())
        return ObservationRejected{"unknown_plugin", "Find the plugin name with list_plugins."};
    if (query == Query::list)
        wire_json::replace(&detail, {{"items", transfer::move(items)}});
    else if (name.empty()) {
        wire_json::replace(
            &detail, {{"first_party_count", first},
                      {"third_party_count", data.roster.rows.size() - first},
                      {"attached_count", attached},
                      {"enabled_count", missing.empty() ? ir::Json(enabled) : ir::Json(nullptr)},
                      {"generation_count", generations},
                      {"cleanup_pending_count", cleanup},
                      {"scan_status", std::exchange(data.scan_status, {})},
                      {"scan_errors", transfer::move(data).scan_errors}});
    }
    wire_json::put(&detail, "diagnostics",
                   {{"observed_at", transfer::move(timestamp)},
                    {"source", "resident"},
                    {"partial", !missing.empty()},
                    {"unavailable_sections", transfer::move(missing)}});
    return detail;
}
inline NativeToolSpec declaration(Query query, Observe observe, std::string root) {
    bool list = query == Query::list;
    std::string alias = list ? "list_plugins" : "inspect_plugin";
    ir::Json properties = ir::Json::object();
    if (!list)
        wire_json::put(
            &properties, "name",
            {{"anyOf", ir::Json::array({{{"type", "string"}, {"minLength", 1}, {"pattern", "\\S"}},
                                        {{"type", "null"}}})},
             {"default", nullptr},
             {"description",
              "Exact plugin name from list_plugins. Omit for hub health and counts."}});
    ir::Json schema{{"type", "object"},
                    {"properties", transfer::move(properties)},
                    {"additionalProperties", false}};
    auto description =
        list
            ? "List known first-party and third-party plugins with usable names and enabled/attached status."
            : "Inspect plugin hub health and counts, or one named plugin's complete lifecycle, dependencies, cleanup and installation state.";
    auto prepare = NativeToolPreparation{
        [query, observe = transfer::move(observe),
         root = transfer::move(root)](ToolCallRequest request) -> NativeToolWork {
            // Read the loop-owned membership before suspension. The worker receives
            // a detached copy and cannot call back into a retired plugin generation.
            auto data = observe();
            auto run = inspection_handler(
                "plugins",
                [query, snapshot = ff_static::pending(transfer::move(data)),
                 path = ff_static::pending(root)](
                    ir::Json args, std::string timestamp) mutable -> ObservationPayload {
                    if (!args.is_object() ||
                        (!args.empty() &&
                         (query == Query::list || args.size() != 1 || !args.contains("name"))))
                        return ObservationRejected{"invalid_arguments",
                                                   "Unexpected plugin inspection arguments."};
                    std::string name;
                    if (args.contains("name") && !args["name"].is_null()) {
                        if (args["name"].is_string())
                            name.assign(text::strip(args["name"].get<std::string>()));
                        if (name.empty())
                            return ObservationRejected{"invalid_arguments",
                                                       "Expected a nonempty plugin name."};
                    }

                    auto data = snapshot.steal();
                    if (!data)
                        return Fault{FaultKind::unavailable, Extent::not_applied,
                                     "resident plugin roster unavailable"};
                    return render(transfer::move(data).value(), query, transfer::move(name),
                                  transfer::move(timestamp), path.steal());
                });
            return [run = transfer::move(run),
                    pending = ff_static::pending(transfer::move(request))]() mutable {
                return run(pending.steal());
            };
        }};
    NativeToolSpec tool{ToolSchedule::parallel,
                        {alias, description, transfer::move(schema)},
                        list ? "intro_module_plugins_list" : "intro_module_plugins_inspect",
                        "plugin",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank =
        list ? execution::search::Record{.alias = alias,
                                         .lower_alias = alias,
                                         .domain = tool.domain,
                                         .alias_words = {"list", "plugins"},
                                         .alias_action = {"list"},
                                         .objects = {"plugin", "plugins"},
                                         .vocabulary = {"plugin", "plugins"},
                                         .purpose = {"list", "known", "first", "third", "party",
                                                     "plugins", "usable", "names", "enabled",
                                                     "attached", "status"},
                                         .primary = {"list"}}
             : execution::search::Record{
                   .alias = alias,
                   .lower_alias = alias,
                   .domain = tool.domain,
                   .alias_words = {"inspect", "plugin"},
                   .alias_action = {"inspect"},
                   .objects = {"plugin", "plugins"},
                   .vocabulary = {"plugin", "plugins"},
                   .purpose = {"inspect", "plugin", "hub", "health", "counts", "named", "complete",
                               "lifecycle", "dependencies", "cleanup", "installation", "state"},
                   .primary = {"inspect"},
                   .intents = {
                       {{"inspect", "plugin", "loading", "failure", "dependencies"}, {"inspect"}},
                       {{"check", "plugin", "generation", "recent", "errors"}, {"check"}}}};
    if (!list)
        rank.vocabulary.insert(rank.vocabulary.end(),
                               {"state", "status", "health", "details", "generation", "dependency",
                                "dependencies", "cleanup", "error", "errors", "installation"});
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    for (std::size_t i = 0; i < rank.intents.size(); ++i)
        rank.intent_doc.insert(rank.intent_doc.end(), rank.intents[i].words.begin(),
                               rank.intents[i].words.end());
    tool.discovery.emplace(NativeDiscovery{
        "plugins",
        "introspection",
        "",
        transfer::move(rank),
        {{"tags", ir::Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          list
              ? "When you need to find which module owns a capability, or how to detach/attach a specific plugin (e.g. bunshin, mcp). The authoritative source for module ownership and lifecycle state. Missing entries can indicate an undiscovered or invalid manifest; inspect the configured plugin directory and rescan_plugins results."
              : "Omit name for hub health, scan errors and counts. Supply name for one plugin's load, reload, dependencies, cleanup, installation and recent errors. Dependencies are references, not recursively expanded plugin states."},
         {"do_not_use_when",
          list
              ? "Checking core/channel/execution internals (use their own show/observe). Searching capabilities by function (use search_tools)."
              : "Discovering plugin names (use list_plugins). Specific asynchronous package jobs (use inspect_package_status)."}}});
    return tool;
}
}
