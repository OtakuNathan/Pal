#pragma once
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

inline ToolCallOutcome inspect(Query kind, std::string alias, ToolCallRequest request,
                               channel::HubObservation view, std::string database) {
    bool incomplete = false;
    auto handler = observation_handler(
        "channel", std::move(alias), [&](std::string timestamp) -> ObservationPayload {
            if (view.code != channel::HubCode::ok)
                return ObservationFailure{"channel_unavailable", "Channel owner unavailable",
                                          static_cast<int>(view.code)};
            std::vector<std::string> ids;
            for (auto& row : view.rows)
                if (kind == Query::state || row.published)
                    ids.push_back(row.id);
            auto read = cfg::observed(std::move(database), std::move(ids));
            auto* records = std::get_if<cfg::Observed>(&read);
            Json errors = Json::object(), items = Json::array(), unknown = Json::object();
            size_t attached = 0, enabled = 0, published = 0;
            for (auto& row : view.rows) {
                if (kind == Query::list && !row.published)
                    continue;
                bool active = row.attached && row.accepts;
                auto unavailable = [&](cfg::Fault failure) {
                    errors[row.id] =
                        "Channel state read failed, sqlite=" + std::to_string(failure.sqlite_code);
                };
                if (!records)
                    unavailable(std::get<cfg::Fault>(read));
                else if (auto it = records->find(row.id); it != records->end()) {
                    if (auto* failed = std::get_if<cfg::Fault>(&it->second))
                        unavailable(*failed);
                    else {
                        auto& record = std::get<cfg::Endpoint>(it->second);
                        if (record.kind != row.kind)
                            errors[row.id] = "Channel identity differs from mounted generation";
                        else if (!row.attached)
                            active = record.enabled;
                    }
                }
                attached += row.attached;
                published += row.published;
                enabled += active;
                if (kind != Query::list)
                    continue;
                if (!row.paired)
                    unknown[row.id] = "pairing_unavailable";
                items.push_back({{"name", row.id},
                                 {"endpoint_id", row.id},
                                 {"channel_kind", row.kind},
                                 {"provider_id", row.provider},
                                 {"enabled", active},
                                 {"attached", row.attached},
                                 {"paired", row.paired ? Json(*row.paired) : Json(nullptr)},
                                 {"default_destination_available", row.has_destination}});
            }
            if (!records && errors.empty())
                return ObservationFailure{"channel_state_read_failed", "Channel state unavailable",
                                          std::get<cfg::Fault>(read).sqlite_code};
            Json diagnostics{{"observed_at", std::move(timestamp)},
                             {"source", "resident"},
                             {"partial", !unknown.empty()},
                             {"unavailable_sections", std::move(unknown)}};
            if (kind == Query::state) {
                bool degraded = !errors.empty();
                return Json{{"endpoint_count", view.rows.size()},
                            {"published_endpoint_count", published},
                            {"attached_count", attached},
                            {"enabled_count", enabled},
                            {"state_errors", std::move(errors)},
                            {"health",
                             {{"status", degraded ? "degraded" : "unknown"},
                              {"reason", degraded ? "inventory_read_failed"
                                                  : "endpoint_health_requires_object_inspection"}}},
                            {"diagnostics", std::move(diagnostics)}};
            }
            Json result{{"items", std::move(items)}};
            if (diagnostics["partial"] == true)
                result["diagnostics"] = std::move(diagnostics);
            if (!errors.empty()) {
                incomplete = true;
                result["state_errors"] = std::move(errors);
                result["error_code"] = "channel_state_read_failed";
            }
            return result;
        });
    auto result = handler(request);
    if (auto* reply = std::get_if<ToolCallResult>(&result); reply && incomplete) {
        reply->result.value.ok = false;
        reply->result.value.status = "error";
        reply->receipt =
            InvocationReceipt{InvocationKind::failed, ir::Effect::none, execution::Retry::safe};
    }
    return result;
}
inline NativeToolSpec declaration(Query kind, Observe observe, std::string root) {
    bool list = kind == Query::list;
    NativeToolSpec tool;
    tool.definition.name = list ? "list_channel_endpoints" : "inspect_channel_state";
    tool.definition.input_schema = {
        {"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};
    tool.canonical = list ? "intro_module_channel_list" : "intro_module_channel_show";
    tool.domain = "channel";
    tool.definition.description = tool.summary =
        list
            ? "List configured channel endpoints and their usable names."
            : "Inspect the channel hub's inventory, publication and routing state without expanding endpoint diagnostics.";
    tool.mode = execution::Mode::indirect;
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    if (list) {
        rank.alias_words = {"list", "channel", "endpoints"};
        rank.alias_action = rank.primary = {"list"};
        rank.objects = {"endpoint", "endpoints"};
        rank.purpose = {"list", "configured", "channel", "endpoints", "their", "usable", "names"};
        rank.domain_base = {"list", "configured", "channel", "endpoint", "their", "usable", "name"};
    } else {
        rank.alias_words = {"inspect", "channel", "state"};
        rank.alias_action = rank.primary = {"inspect"};
        rank.objects = {"state", "status", "health", "hub"};
        rank.purpose = {"inspect",     "channel", "hub",  "inventory",
                        "publication", "routing", "state"};
        rank.domain_base = rank.purpose;
    }
    rank.vocabulary = rank.objects;
    tool.discovery = NativeDiscovery{
        "channel",
        "introspection",
        "",
        std::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "local_read"},
           {"idempotency", "idempotent"},
           {"lifecycle_access", "shared"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          list
              ? "Need to discover available endpoint names, their channel kind, enabled/attached/paired status. An empty list means no endpoints are configured or discovered; inspect the channel provider configuration."
              : "Checking channel-wide availability or why endpoints are missing from discovery."},
         {"do_not_use_when",
          list
              ? "You already know the endpoint name. If endpoints exist, use inspect_channel_endpoint for an in-depth diagnosis; endpoint-specific tools are available only while endpoints exist."
              : "If endpoints exist, use inspect_channel_endpoint for one endpoint's complete diagnostics. Finding endpoint names; use list_channel_endpoints."}}};
    tool.handler = NativeToolPreparation{
        [kind, alias = tool.definition.name, observe = std::move(observe),
         database = root + "/pal.sqlite3"](ToolCallRequest request) -> NativeToolWork {
            auto view = request.arguments.empty()
                            ? observe()
                            : channel::HubObservation{channel::HubCode::invalid_snapshot};
            return [kind, alias, request = std::move(request), view = std::move(view),
                    database]() mutable {
                return inspect(kind, std::move(alias), std::move(request), std::move(view),
                               std::move(database));
            };
        }};
    return tool;
}
}
