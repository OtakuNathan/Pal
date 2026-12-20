#include "channel_observation.hpp"
#include <pal_native/text_trim.hpp>

namespace pal::native_v1::bootstrap::channel_observation {
namespace {
using channel::EndpointObservation;
ObservationPayload endpoint(channel::HubObservation view, std::string name, std::string database,
                            std::string stamp) {
    if (view.code != channel::HubCode::ok)
        return ObservationFailure{"channel_unavailable", "Channel owner unavailable",
                                  static_cast<int>(view.code)};
    if (view.rows.empty())
        return ObservationRejected{
            "unknown_target",
            "Unknown endpoint name. Use list_channel_endpoints to find a published endpoint."};
    auto& row = view.rows.front();
    if (view.rows.size() != 1 || row.id != name || !row.details || !row.published || !row.attached)
        return ObservationFailure{"channel_unavailable", "Endpoint publication changed"};
    auto& detail = *row.details;
    auto state = detail.lifecycle;
    Json unavailable = Json::object();
    Json hub{{"lifecycle_state", "attached"},
             {"transition_epoch", detail.epoch},
             {"provider_id", row.provider},
             {"physical_present", state.physical},
             {"transport_present", state.transport},
             {"published", state.published},
             {"publish_when_ready", state.intent},
             {"last_error", detail.diagnostic_present ? "Hub diagnostic present" : ""}};
    Json value{{"endpoint_id", name},
               {"provider_id", row.provider},
               {"enabled", row.attached && row.accepts},
               {"attached", row.attached},
               {"runtime_endpoint_present", state.transport},
               {"channel_kind", row.kind},
               {"endpoint_type", row.kind},
               {"paired", row.paired ? Json(*row.paired) : Json(nullptr)},
               {"inspection_status", "ok"}};
    auto read = cfg::observed(std::move(database), {name});
    auto failed = [&](cfg::Fault failure) {
        value["state_error"] =
            "Channel state read failed, sqlite=" + std::to_string(failure.sqlite_code);
        unavailable["durable_config"] = "durable_config_read_failed";
    };
    if (auto* fault = std::get_if<cfg::Fault>(&read))
        failed(*fault);
    else {
        auto& rows = std::get<cfg::Observed>(read);
        if (auto it = rows.find(name); it != rows.end()) {
            if (auto* error = std::get_if<cfg::Fault>(&it->second))
                failed(*error);
            else if (std::get<cfg::Endpoint>(it->second).kind != row.kind)
                failed({SQLITE_MISMATCH});
        }
    }
    if (detail.socket || row.kind == "null") {
        // Local delivery uses direct physical outboxes. No separate hub retention queue.
        hub.update(Json{{"buffer_overflowed", false},
                        {"buffered_delivery_count", 0},
                        {"buffered_text_bytes", 0},
                        {"oldest_buffered_seconds", 0.0},
                        {"transport_backlog_count", 0}});
        Json section{
            {"endpoint_id", name}, {"provider_id", row.provider}, {"inspection_status", "ok"}};
        auto auth = section, health = section, backlog = section;
        auth["authorized"] = true;
        health["attached"] = row.attached;
        health["enabled"] = row.attached && row.accepts;
        health["endpoint_hub"] = hub;
        backlog["endpoint_hub"] = hub;
        backlog["attachment_outbox_size"] = 0;
        backlog["status_outbox_size"] = 0;
        if (detail.socket) {
            auto& socket = *detail.socket;
            value["binding_key"] = socket.path;
            auth["paired"] = true;
            auth["socket_path"] = socket.path;
            health["socket_path"] = socket.path;
            health["session_count"] = socket.sessions;
            health["healthy"] = socket.listening;
            backlog["inbox_size"] = socket.inbox;
            backlog["outbox_size"] = socket.outbox;
        } else {
            value["binding_key"] = "/dev/null";
            auth["requires_auth"] = false;
            health["delivery_mode"] = "discard";
            health["healthy"] = row.attached;
            health["accepts_ingress"] = false;
            backlog["inbox_size"] = 0;
            backlog["outbox_size"] = 0;
        }
        value["auth"] = std::move(auth);
        value["health"] = std::move(health);
        value["backlog"] = std::move(backlog);
    } else {
        for (auto key : {"auth", "health", "backlog"}) {
            unavailable[key] = "provider_observation_unavailable";
            value[key] = {{"inspection_status", "unavailable"},
                          {"reason", "provider_observation_unavailable"}};
        }
    }
    value["endpoint_hub"] = std::move(hub);
    value["diagnostics"] = {{"source", "resident"},
                            {"observed_at", std::move(stamp)},
                            {"partial", !unavailable.empty()},
                            {"unavailable_sections", std::move(unavailable)}};
    return value;
}
}
NativeToolSpec endpoint_declaration(ObserveEndpoint observe, std::string root) {
    NativeToolSpec tool;
    tool.definition.name = "inspect_channel_endpoint";
    tool.definition.input_schema = {
        {"type", "object"},
        {"properties",
         {{"name",
           {{"type", "string"},
            {"description", "Unique endpoint name returned by list_channel_endpoints."}}}}},
        {"required", Json::array({"name"})},
        {"additionalProperties", false}};
    tool.canonical = "intro_endpoint_channel_inspect";
    tool.domain = "channel";
    tool.definition.description = tool.summary =
        "Inspect one channel endpoint's lifecycle, authentication, connection health and message backlog together.";
    tool.mode = execution::Mode::indirect;
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"inspect", "channel", "endpoint"};
    rank.alias_action = rank.primary = {"inspect"};
    rank.objects = {"endpoint", "endpoints"};
    rank.vocabulary = {"status",      "state",    "show",           "get",           "check",
                       "health",      "auth",     "authentication", "authorization", "credential",
                       "credentials", "backlog",  "queue",          "queued",        "message",
                       "messages",    "pending",  "undelivered",    "connectivity",  "connection",
                       "network",     "endpoint", "endpoints"};
    rank.purpose = {"inspect",    "channel", "endpoint", "lifecycle", "authentication",
                    "connection", "health",  "message",  "backlog",   "together"};
    rank.domain_base = {
        "inspect", "channel", "endpoint", "lifecycle",   "authentication", "connection",
        "health",  "message", "backlog",  "together",    "status",         "state",
        "show",    "get",     "check",    "auth",        "authorization",  "credential",
        "queue",   "queued",  "pending",  "undelivered", "connectivity",   "network"};
    rank.intents = {
        {{"check", "endpoint", "connection", "health", "pending", "messages", "message"},
         {"check"}},
        {{"inspect", "channel", "endpoint", "authentication"}, {"inspect"}}};
    for (auto const& intent : rank.intents)
        rank.intent_doc.insert(rank.intent_doc.end(), intent.words.begin(), intent.words.end());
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
          "Diagnosing a specific endpoint, including delivery, authentication or queued-message failures. Successful inspection does not imply a healthy connection."},
         {"do_not_use_when",
          "Finding endpoint names (use list_channel_endpoints). Channel-wide inventory state (use inspect_channel_state)."}}};
    tool.handler = NativeToolPreparation{[observe = std::move(observe), db = root + "/pal.sqlite3"](
                                             ToolCallRequest request) -> NativeToolWork {
        auto& args = request.arguments;
        std::string name;
        std::string_view invalid;
        if (!args.contains("name"))
            invalid = "name is required";
        else if (!args["name"].is_string())
            invalid = "name must be a string";
        else if (args.size() != 1)
            invalid = "unexpected argument; accepted field: name";
        else if ((name = text::strip(args["name"].get<std::string>())).empty() ||
                 name.find('\0') != name.npos)
            invalid = "name must be nonblank and contain no NUL";
        auto view = invalid.empty() ? observe(name)
                                    : channel::HubObservation{channel::HubCode::invalid_snapshot};
        return [view = std::move(view), name = std::move(name), invalid, db,
                request = std::move(request)]() mutable {
            auto handler = inspection_handler(
                "channel", [&](Json, std::string timestamp) -> ObservationPayload {
                    if (!invalid.empty())
                        return ObservationRejected{"invalid_arguments", std::string(invalid)};
                    return endpoint(std::move(view), std::move(name), std::move(db),
                                    std::move(timestamp));
                });
            return handler(request);
        };
    }};
    return tool;
}
}
