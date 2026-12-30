#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "channel_observation.hpp"
#include <pal_native/text_trim.hpp>

namespace pal::native_v1::bootstrap::channel_observation {
namespace {
using channel::EndpointObservation;
std::variant<std::string, ObservationRejected> endpoint_name(Json args) {
    auto name = args.find("name");
    if (name == args.end())
        return ObservationRejected{"invalid_arguments", "name is required"};
    if (!name->is_string())
        return ObservationRejected{"invalid_arguments", "name must be a string"};
    if (args.size() != 1)
        return ObservationRejected{"invalid_arguments",
                                   "unexpected argument; accepted field: name"};
    auto value = text::strip(name->get<std::string>());
    if (value.empty() || value.find('\0') != value.npos)
        return ObservationRejected{"invalid_arguments", "name must be nonblank and contain no NUL"};
    return value;
}

ObservationPayload endpoint(channel::HubObservation view, std::string name, std::string database,
                            std::string stamp) {
    if (view.code != channel::HubCode::ok)
        return ObservationFailure{"channel_unavailable", "Channel owner unavailable",
                                  static_cast<int>(view.code)};
    if (view.rows.empty())
        return ObservationRejected{
            "unknown_target",
            "Unknown endpoint name. Use list_channel_endpoints to find a published endpoint."};
    auto row = view.rows.cbegin();
    if (view.rows.size() != 1 || row->id != name || !row->details || !row->published ||
        !row->attached)
        return ObservationFailure{"channel_unavailable", "Endpoint publication changed"};
    auto* detail = &row->details.value();
    auto state = detail->lifecycle;
    Json unavailable = Json::object();
    Json hub{{"lifecycle_state", "attached"},
             {"transition_epoch", detail->epoch},
             {"provider_id", row->provider},
             {"physical_present", state.physical},
             {"transport_present", state.transport},
             {"published", state.published},
             {"publish_when_ready", state.intent},
             {"last_error", detail->diagnostic_present ? "Hub diagnostic present" : ""}};
    Json value{{"endpoint_id", name},
               {"provider_id", row->provider},
               {"enabled", row->attached && row->accepts},
               {"attached", row->attached},
               {"runtime_endpoint_present", state.transport},
               {"channel_kind", row->kind},
               {"endpoint_type", row->kind},
               {"paired", row->paired ? Json(*row->paired) : Json(nullptr)},
               {"inspection_status", "ok"}};
    auto read = cfg::observed(transfer::move(database), {name});
    auto failed = [doc = &value, missing = &unavailable](cfg::Fault failure) {
        wire_json::put(doc, "state_error",
                       "Channel state read failed, sqlite=" + std::to_string(failure.sqlite_code));
        wire_json::put(missing, "durable_config", "durable_config_read_failed");
    };
    if (auto* fault = std::get_if<cfg::Fault>(&read))
        failed(*fault);
    else {
        auto* rows = std::get_if<cfg::Observed>(&read);
        if (auto it = rows->find(name); it != rows->end()) {
            if (auto* error = std::get_if<cfg::Fault>(&it->second))
                failed(*error);
            else if (std::get<cfg::Endpoint>(it->second).kind != row->kind)
                failed({SQLITE_MISMATCH});
        }
    }
    if (detail->socket || row->kind == "null") {
        // Local delivery uses direct physical outboxes. No separate hub retention queue.
        hub.update(Json{{"buffer_overflowed", false},
                        {"buffered_delivery_count", 0},
                        {"buffered_text_bytes", 0},
                        {"oldest_buffered_seconds", 0.0},
                        {"transport_backlog_count", 0}});
        Json section{
            {"endpoint_id", name}, {"provider_id", row->provider}, {"inspection_status", "ok"}};
        auto auth = section, health = section, backlog = section;
        wire_json::put(&auth, "authorized", true);
        wire_json::put(&health, "attached", row->attached);
        wire_json::put(&health, "enabled", row->attached && row->accepts);
        wire_json::put(&health, "endpoint_hub", hub);
        wire_json::put(&backlog, "endpoint_hub", hub);
        wire_json::put(&backlog, "attachment_outbox_size", 0);
        wire_json::put(&backlog, "status_outbox_size", 0);
        if (detail->socket) {
            auto* socket = &detail->socket.value();
            wire_json::put(&value, "binding_key", socket->path);
            wire_json::put(&auth, "paired", true);
            wire_json::put(&auth, "socket_path", socket->path);
            wire_json::put(&health, "socket_path", socket->path);
            wire_json::put(&health, "session_count", socket->sessions);
            wire_json::put(&health, "healthy", socket->listening);
            wire_json::put(&backlog, "inbox_size", socket->inbox);
            wire_json::put(&backlog, "outbox_size", socket->outbox);
        } else {
            wire_json::put(&value, "binding_key", "/dev/null");
            wire_json::put(&auth, "requires_auth", false);
            wire_json::put(&health, "delivery_mode", "discard");
            wire_json::put(&health, "healthy", row->attached);
            wire_json::put(&health, "accepts_ingress", false);
            wire_json::put(&backlog, "inbox_size", 0);
            wire_json::put(&backlog, "outbox_size", 0);
        }
        wire_json::put(&value, "auth", transfer::move(auth));
        wire_json::put(&value, "health", transfer::move(health));
        wire_json::put(&value, "backlog", transfer::move(backlog));
    } else {
        for (auto key : {"auth", "health", "backlog"}) {
            wire_json::put(&unavailable, key, "provider_observation_unavailable");
            wire_json::put(&value, key,
                           {{"inspection_status", "unavailable"},
                            {"reason", "provider_observation_unavailable"}});
        }
    }
    wire_json::put(&value, "endpoint_hub", transfer::move(hub));
    wire_json::put(&value, "diagnostics",
                   {{"source", "resident"},
                    {"observed_at", transfer::move(stamp)},
                    {"partial", !unavailable.empty()},
                    {"unavailable_sections", transfer::move(unavailable)}});
    return value;
}
}
NativeToolSpec endpoint_declaration(ObserveEndpoint observe, std::string root) {
    auto name = "inspect_channel_endpoint";
    auto description =
        "Inspect one channel endpoint's lifecycle, authentication, connection health and message backlog together.";
    auto prepare = NativeToolPreparation{[observe = transfer::move(observe),
                                          db = root + "/pal.sqlite3"](
                                             ToolCallRequest request) -> NativeToolWork {
        auto selected = endpoint_name(std::exchange(request.arguments, {}));
        auto view = std::holds_alternative<std::string>(selected)
                        ? observe(std::get<std::string>(selected))
                        : channel::HubObservation{channel::HubCode::invalid_snapshot};
        auto handler = inspection_handler(
            "channel", ff_static::bind_once(
                           [](channel::HubObservation view,
                              std::variant<std::string, ObservationRejected> selected,
                              std::string db, Json, std::string timestamp) -> ObservationPayload {
                               if (std::holds_alternative<ObservationRejected>(selected))
                                   return std::get<ObservationRejected>(transfer::move(selected));
                               return endpoint(transfer::move(view),
                                               std::get<std::string>(transfer::move(selected)),
                                               transfer::move(db), transfer::move(timestamp));
                           },
                           transfer::move(view), transfer::move(selected), db));
        return prepared_inspection(transfer::move(handler), transfer::move(request));
    }};
    NativeToolSpec tool{
        ToolSchedule::parallel,
        {name,
         description,
         {{"type", "object"},
          {"properties",
           {{"name",
             {{"type", "string"},
              {"description", "Unique endpoint name returned by list_channel_endpoints."}}}}},
          {"required", Json::array({"name"})},
          {"additionalProperties", false}}},
        "intro_endpoint_channel_inspect",
        "channel",
        description,
        {},
        execution::Mode::indirect,
        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = name,
        .lower_alias = name,
        .domain = tool.domain,
        .alias_words = {"inspect", "channel", "endpoint"},
        .alias_action = {"inspect"},
        .objects = {"endpoint", "endpoints"},
        .vocabulary = {"status",      "state",    "show",           "get",           "check",
                       "health",      "auth",     "authentication", "authorization", "credential",
                       "credentials", "backlog",  "queue",          "queued",        "message",
                       "messages",    "pending",  "undelivered",    "connectivity",  "connection",
                       "network",     "endpoint", "endpoints"},
        .purpose = {"inspect", "channel", "endpoint", "lifecycle", "authentication", "connection",
                    "health", "message", "backlog", "together"},
        .primary = {"inspect"},
        .domain_base = {"inspect",        "channel",     "endpoint",     "lifecycle",
                        "authentication", "connection",  "health",       "message",
                        "backlog",        "together",    "status",       "state",
                        "show",           "get",         "check",        "auth",
                        "authorization",  "credential",  "queue",        "queued",
                        "pending",        "undelivered", "connectivity", "network"},
        .intents = {
            {{"check", "endpoint", "connection", "health", "pending", "messages", "message"},
             {"check"}},
            {{"inspect", "channel", "endpoint", "authentication"}, {"inspect"}}}};
    for (std::size_t i = 0; i < rank.intents.size(); ++i)
        rank.intent_doc.insert(rank.intent_doc.end(), rank.intents[i].words.begin(),
                               rank.intents[i].words.end());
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
          "Diagnosing a specific endpoint, including delivery, authentication or queued-message failures. Successful inspection does not imply a healthy connection."},
         {"do_not_use_when",
          "Finding endpoint names (use list_channel_endpoints). Channel-wide inventory state (use inspect_channel_state)."}}});
    return tool;
}
}
