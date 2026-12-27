#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "observation_tool.hpp"
#include "../channel/endpoint_observation.hpp"
#include "../channel/hub_directory.hpp"

namespace pal::native_v1::bootstrap::channel_observation {
enum class Query { state, list };
using Observe = std::function<channel::HubObservation()>;
using ObserveEndpoint = std::function<channel::HubObservation(std::string)>;
[[nodiscard]] NativeToolSpec endpoint_declaration(ObserveEndpoint, std::string root);
using ir::Json;
namespace cfg = channel::configuration;

inline ObservationPayload summarize(Query kind, channel::HubObservation view, std::string database,
                                    std::string timestamp) {
    if (view.code != channel::HubCode::ok)
        return ObservationFailure{"channel_unavailable", "Channel owner unavailable",
                                  static_cast<int>(view.code)};
    std::vector<std::string> ids;
    for (auto row = view.rows.cbegin(); row != view.rows.cend(); ++row)
        if (kind == Query::state || row->published)
            ids.push_back(row->id);
    auto read = cfg::observed(transfer::move(database), transfer::move(ids));
    auto* records = std::get_if<cfg::Observed>(&read);
    Json errors = Json::object(), items = Json::array(), unknown = Json::object();
    size_t attached = 0, enabled = 0, published = 0;
    for (auto row = view.rows.cbegin(); row != view.rows.cend(); ++row) {
        if (kind == Query::list && !row->published)
            continue;
        bool active = row->attached && row->accepts;
        auto unavailable = [target = &errors, row](cfg::Fault failure) {
            wire_json::put(target, row->id,
                           "Channel state read failed, sqlite=" +
                               std::to_string(failure.sqlite_code));
        };
        if (!records)
            unavailable(std::get<cfg::Fault>(read));
        else if (auto it = records->find(row->id); it != records->end()) {
            if (auto* failed = std::get_if<cfg::Fault>(&it->second))
                unavailable(*failed);
            else {
                auto* record = std::get_if<cfg::Endpoint>(&it->second);
                if (record->kind != row->kind)
                    wire_json::put(&errors, row->id,
                                   "Channel identity differs from mounted generation");
                else if (!row->attached)
                    active = record->enabled;
            }
        }
        attached += row->attached;
        published += row->published;
        enabled += active;
        if (kind != Query::list)
            continue;
        if (!row->paired)
            wire_json::put(&unknown, row->id, "pairing_unavailable");
        items.push_back({{"name", row->id},
                         {"endpoint_id", row->id},
                         {"channel_kind", row->kind},
                         {"provider_id", row->provider},
                         {"enabled", active},
                         {"attached", row->attached},
                         {"paired", row->paired ? Json(*row->paired) : Json(nullptr)},
                         {"default_destination_available", row->has_destination}});
    }
    if (!records && errors.empty())
        return ObservationFailure{"channel_state_read_failed", "Channel state unavailable",
                                  std::get<cfg::Fault>(read).sqlite_code};
    Json diagnostics{{"observed_at", transfer::move(timestamp)},
                     {"source", "resident"},
                     {"partial", !unknown.empty()},
                     {"unavailable_sections", transfer::move(unknown)}};
    if (kind == Query::state) {
        bool degraded = !errors.empty();
        return Json{{"endpoint_count", view.rows.size()},
                    {"published_endpoint_count", published},
                    {"attached_count", attached},
                    {"enabled_count", enabled},
                    {"state_errors", transfer::move(errors)},
                    {"health",
                     {{"status", degraded ? "degraded" : "unknown"},
                      {"reason", degraded ? "inventory_read_failed"
                                          : "endpoint_health_requires_object_inspection"}}},
                    {"diagnostics", transfer::move(diagnostics)}};
    }
    Json result{{"items", transfer::move(items)}};
    if (diagnostics["partial"] == true)
        wire_json::put(&result, "diagnostics", transfer::move(diagnostics));
    if (!errors.empty()) {
        wire_json::put(&result, "state_errors", transfer::move(errors));
        wire_json::put(&result, "error_code", "channel_state_read_failed");
        return ObservationPartial{transfer::move(result)};
    }
    return result;
}
inline NativeToolSpec declaration(Query kind, Observe observe, std::string root) {
    bool list = kind == Query::list;
    auto name = list ? "list_channel_endpoints" : "inspect_channel_state";
    auto description =
        list
            ? "List configured channel endpoints and their usable names."
            : "Inspect the channel hub's inventory, publication and routing state without expanding endpoint diagnostics.";
    auto prepare = NativeToolPreparation{
        [kind, alias = std::string(name), observe = transfer::move(observe),
         database = root + "/pal.sqlite3"](ToolCallRequest request) -> NativeToolWork {
            auto view = request.arguments.empty()
                            ? observe()
                            : channel::HubObservation{channel::HubCode::invalid_snapshot};
            auto handler = observation_handler(
                "channel", alias,
                [kind, view = transfer::move(view), database](std::string timestamp) mutable {
                    return summarize(kind, std::exchange(view, {}), std::exchange(database, {}),
                                     transfer::move(timestamp));
                });
            return
                [handler = transfer::move(handler), request = transfer::move(request)]() mutable {
                    return handler(std::exchange(request, {}));
                };
        }};
    NativeToolSpec tool{
        ToolSchedule::parallel,
        {name,
         description,
         {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}}},
        list ? "intro_module_channel_list" : "intro_module_channel_show",
        "channel",
        description,
        {},
        execution::Mode::indirect,
        transfer::move(prepare)};
    auto rank =
        list ? execution::search::Record{.alias = name,
                                         .lower_alias = name,
                                         .domain = tool.domain,
                                         .alias_words = {"list", "channel", "endpoints"},
                                         .alias_action = {"list"},
                                         .objects = {"endpoint", "endpoints"},
                                         .purpose = {"list", "configured", "channel", "endpoints",
                                                     "their", "usable", "names"},
                                         .primary = {"list"},
                                         .domain_base = {"list", "configured", "channel",
                                                         "endpoint", "their", "usable", "name"}}
             : execution::search::Record{.alias = name,
                                         .lower_alias = name,
                                         .domain = tool.domain,
                                         .alias_words = {"inspect", "channel", "state"},
                                         .alias_action = {"inspect"},
                                         .objects = {"state", "status", "health", "hub"},
                                         .purpose = {"inspect", "channel", "hub", "inventory",
                                                     "publication", "routing", "state"},
                                         .primary = {"inspect"},
                                         .domain_base = {"inspect", "channel", "hub", "inventory",
                                                         "publication", "routing", "state"}};
    rank.vocabulary.assign(rank.objects.begin(), rank.objects.end());
    tool.discovery.emplace(NativeDiscovery{
        "channel",
        "introspection",
        "",
        transfer::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          list
              ? "Need to discover available endpoint names, their channel kind, enabled/attached/paired status. An empty list means no endpoints are configured or discovered; inspect the channel provider configuration."
              : "Checking channel-wide availability or why endpoints are missing from discovery."},
         {"do_not_use_when",
          list
              ? "You already know the endpoint name. If endpoints exist, use inspect_channel_endpoint for an in-depth diagnosis; endpoint-specific tools are available only while endpoints exist."
              : "If endpoints exist, use inspect_channel_endpoint for one endpoint's complete diagnostics. Finding endpoint names; use list_channel_endpoints."}}});
    return tool;
}
}
