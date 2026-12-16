#pragma once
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
    for (auto const& [id, m] : data.live) {
        if (std::ranges::any_of(data.roster.rows,
                                [&](auto const& row) { return row.manifest.id == id; }))
            continue;
        if (m.channel_version.empty())
            return Fault{FaultKind::stale, Extent::not_applied, "plugin declaration missing"};
        p::ManifestFacts facts{};
        facts.id = id;
        facts.version = m.channel_version;
        facts.source = m.third_party ? p::Source::third_party : p::Source::first_party;
        data.roster.rows.push_back({std::move(facts), m.enabled});
    }
    std::ranges::sort(data.roster.rows, {}, [](auto const& row) {
        return std::pair{row.manifest.source, row.manifest.id};
    });
    ir::Json items = ir::Json::array(), missing = ir::Json::object(), detail;
    std::size_t first = 0, attached = 0, enabled = 0, cleanup = 0, generations = 0;
    for (auto& row : data.roster.rows) {
        auto& m = row.manifest;
        bool builtin = m.source == p::Source::first_party;
        first += builtin;
        auto member = data.live.find(m.id);
        bool known = member != data.live.end();
        bool mounted = known && member->second.attached;
        bool failed = known && member->second.cleanup_failed;
        bool uncertain = known && member->second.preference_unknown;
        bool preference = known ? member->second.enabled : row.enabled;
        auto revision = known ? member->second.generation : 0;
        attached += mounted;
        enabled += preference && !uncertain;
        cleanup += failed;
        generations += revision != 0;
        if (uncertain)
            missing[m.id + ".enabled"] = "preference_write_unconfirmed";
        if (!name.empty() && name != m.id)
            continue;
        auto state = failed        ? "cleanup_failed"
                     : mounted     ? "attached"
                     : uncertain   ? "unknown"
                     : !preference ? "disabled"
                     : known       ? "detached"
                                   : "discovered";
        ir::Json item = {{"plugin_id", m.id},
                         {"name", m.id},
                         {"module_id", m.module.empty() ? ir::Json(nullptr) : ir::Json(m.module)},
                         {"source", builtin ? "first_party" : "third_party"},
                         {"version", m.version},
                         {"enabled", uncertain ? ir::Json(nullptr) : ir::Json(preference)},
                         {"attached", mounted},
                         {"lifecycle_state", state},
                         {"generation", revision},
                         {"cleanup_pending", failed}};
        if (!name.empty()) {
            std::vector<std::string> blocked;
            for (auto const& dep : m.requires_plugins) {
                auto it = data.live.find(dep);
                if (it == data.live.end() || !it->second.attached || it->second.cleanup_failed)
                    blocked.push_back(dep);
            }
            item["requires_plugins"] = std::move(m.requires_plugins);
            item["requires_ports"] = std::move(m.requires_ports);
            item["blocked_by"] = std::move(blocked);
            item["suspended_by"] =
                known ? ir::Json(member->second.suspended_by) : ir::Json::array();
            item["removal_pending"] = row.removal_pending;
            item["last_load_status"] = state;
            item["preference_unknown"] = uncertain;
            item["cleanup_errors"] =
                failed ? ir::Json::array({"plugin cleanup failed; inspect resident diagnostics"})
                       : ir::Json::array();
            namespace packages = config::packages;
            auto kind = builtin ? packages::Kind::builtin
                        : known && !member->second.channel_version.empty()
                            ? packages::Kind::provider
                            : packages::Kind::plugin;
            auto installation = packages::inspect(std::move(root), packages::Record{kind, m.id});
            if (auto* failed = std::get_if<packages::Failure>(&installation)) {
                item["installation"] = {{"status", "unavailable"},
                                        {"reason", failed->diagnostic},
                                        {"system", failed->system}};
                missing["installation"] = failed->diagnostic;
            } else {
                item["installation"] = std::get<ir::Json>(std::move(installation));
                if (!item["installation"]["errors"].empty())
                    missing["installation"] = "package record read failed";
            }
            missing["config_keys"] = "private_configuration_not_observed";
            detail = std::move(item);
            break;
        }
        if (query == Query::list)
            items.push_back(std::move(item));
    }
    if (!name.empty() && detail.is_null())
        return ObservationRejected{"unknown_plugin", "Find the plugin name with list_plugins."};
    if (query == Query::list)
        detail = {{"items", std::move(items)}};
    else if (name.empty()) {
        detail = {{"first_party_count", first},
                  {"third_party_count", data.roster.rows.size() - first},
                  {"attached_count", attached},
                  {"enabled_count", missing.empty() ? ir::Json(enabled) : ir::Json(nullptr)},
                  {"generation_count", generations},
                  {"cleanup_pending_count", cleanup},
                  {"scan_status", std::move(data.scan_status)},
                  {"scan_errors", std::move(data.scan_errors)}};
    }
    detail["diagnostics"] = {{"observed_at", std::move(timestamp)},
                             {"source", "resident"},
                             {"partial", !missing.empty()},
                             {"unavailable_sections", std::move(missing)}};
    return detail;
}
inline NativeToolSpec declaration(Query query, Observe observe, std::string root) {
    bool list = query == Query::list;
    NativeToolSpec tool;
    tool.definition.name = list ? "list_plugins" : "inspect_plugin";
    tool.domain = "plugin";
    tool.mode = execution::Mode::indirect;
    tool.canonical = list ? "intro_module_plugins_list" : "intro_module_plugins_inspect";
    ir::Json properties = ir::Json::object();
    if (!list)
        properties["name"] = {
            {"anyOf", ir::Json::array({{{"type", "string"}, {"minLength", 1}, {"pattern", "\\S"}},
                                       {{"type", "null"}}})},
            {"default", nullptr},
            {"description",
             "Exact plugin name from list_plugins. Omit for hub health and counts."}};
    tool.definition.input_schema = {
        {"type", "object"}, {"properties", std::move(properties)}, {"additionalProperties", false}};
    tool.definition.description = tool.summary =
        list
            ? "List known first-party and third-party plugins with usable names and enabled/attached status."
            : "Inspect plugin hub health and counts, or one named plugin's complete lifecycle, dependencies, cleanup and installation state.";
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.objects = {"plugin", "plugins"};
    rank.vocabulary = rank.objects;
    if (list) {
        rank.alias_words = {"list", "plugins"};
        rank.alias_action = rank.primary = {"list"};
        rank.purpose = {"list",   "known", "first",   "third",    "party", "plugins",
                        "usable", "names", "enabled", "attached", "status"};
    } else {
        rank.alias_words = {"inspect", "plugin"};
        rank.alias_action = rank.primary = {"inspect"};
        rank.purpose = {"inspect",      "plugin",  "hub",          "health",
                        "counts",       "named",   "complete",     "lifecycle",
                        "dependencies", "cleanup", "installation", "state"};
        rank.vocabulary.insert(rank.vocabulary.end(),
                               {"state", "status", "health", "details", "generation", "dependency",
                                "dependencies", "cleanup", "error", "errors", "installation"});
        rank.intents = {{{"inspect", "plugin", "loading", "failure", "dependencies"}, {"inspect"}},
                        {{"check", "plugin", "generation", "recent", "errors"}, {"check"}}};
        for (auto const& intent : rank.intents)
            rank.intent_doc.insert(rank.intent_doc.end(), intent.words.begin(), intent.words.end());
    }
    rank.domain_base = rank.purpose;
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    tool.discovery = NativeDiscovery{
        "plugins",
        "introspection",
        "",
        std::move(rank),
        {{"tags", ir::Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"lifecycle_access", "shared"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          list
              ? "When you need to find which module owns a capability, or how to detach/attach a specific plugin (e.g. bunshin, mcp). The authoritative source for module ownership and lifecycle state. Missing entries can indicate an undiscovered or invalid manifest; inspect the configured plugin directory and rescan_plugins results."
              : "Omit name for hub health, scan errors and counts. Supply name for one plugin's load, reload, dependencies, cleanup, installation and recent errors. Dependencies are references, not recursively expanded plugin states."},
         {"do_not_use_when",
          list
              ? "Checking core/channel/execution internals (use their own show/observe). Searching capabilities by function (use search_tools)."
              : "Discovering plugin names (use list_plugins). Specific asynchronous package jobs (use inspect_package_status)."}}};
    tool.handler =
        NativeToolPreparation{[query, observe = std::move(observe),
                               root = std::move(root)](ToolCallRequest request) -> NativeToolWork {
            // Read the loop-owned membership before suspension. The worker receives
            // a detached copy and cannot call back into a retired plugin generation.
            auto data = observe();
            return [request = std::move(request), query, data = std::move(data), root]() mutable {
                auto run = inspection_handler(
                    "plugins",
                    [query, data = std::move(data), root = std::move(root)](
                        ir::Json args, std::string timestamp) mutable -> ObservationPayload {
                        if (!args.is_object() ||
                            (!args.empty() &&
                             (query == Query::list || args.size() != 1 || !args.contains("name"))))
                            return ObservationRejected{"invalid_arguments",
                                                       "Unexpected plugin inspection arguments."};
                        std::string name;
                        if (args.contains("name") && !args["name"].is_null()) {
                            if (!args["name"].is_string() ||
                                (name = text::strip(args["name"].get<std::string>())).empty())
                                return ObservationRejected{"invalid_arguments",
                                                           "Expected a nonempty plugin name."};
                        }

                        if (!data)
                            return Fault{FaultKind::unavailable, Extent::not_applied,
                                         "resident plugin roster unavailable"};
                        return render(std::move(*data), query, std::move(name),
                                      std::move(timestamp), std::move(root));
                    });
                return run(request);
            };
        }};
    return tool;
}
}
