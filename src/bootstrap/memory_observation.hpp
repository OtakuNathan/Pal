#pragma once
#include "../include/pal_native/static_flow.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "observation_tool.hpp"
#include "../history/l3_inventory.hpp"

namespace pal::native_v1::bootstrap::memory_observation {
using Json = ir::Json;
struct Snapshot {
    std::optional<std::size_t> turns;
    std::vector<std::string> mounted;
    std::string active, generation;
    config::RuntimeConfig embedding;
    bool read_only{};
};
using Observe = std::function<std::optional<Snapshot>()>;
inline ObservationPayload present(std::optional<Snapshot> view, std::string root,
                                  std::string timestamp) {
    if (!view)
        return ObservationFailure{"memory_unavailable", "Memory owner unavailable"};
    Json unavailable = Json::object();
    if (!view->turns)
        wire_json::put(&unavailable, "l1_count", "Turn table unavailable");
    Json active = nullptr;
    if (!view->active.empty()) {
        namespace l3 = memory::l3_inventory;
        if (view->active == "sqlite_vec_l3") {
            persistence::Descriptor directory(
                ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
            if (!directory.valid())
                return ObservationFailure{"memory_storage_unavailable", "Memory root unavailable",
                                          errno};
            auto target =
                memory::embedding_identity::from_configuration(std::exchange(view->embedding, {}));
            if (!target)
                return ObservationFailure{"memory_configuration_unavailable",
                                          "Embedding identity unavailable"};
            auto result = l3::inspect_generation(transfer::move(root), transfer::move(directory),
                                                 transfer::move(target));
            if (auto* fault = std::get_if<l3::Fault>(&result)) {
                if (fault->stage == l3::Stage::binding || fault->stage == l3::Stage::close)
                    return ObservationFailure{"memory_binding_unconfirmed",
                                              "Memory inventory binding or close failed",
                                              fault->system ? fault->system : fault->sqlite};
                wire_json::put(&unavailable, "active_provider",
                               "Memory generation inventory unavailable");
            } else {
                auto* generation = &std::get<l3::GenerationInventory>(result);
                if (generation->generation != view->generation)
                    return ObservationFailure{"memory_binding_changed", "Memory generation changed",
                                              ESTALE};
                auto const* counts = &generation->counts;
                wire_json::replace(&active,
                                   {{"provider_id", view->active},
                                    {"mounted", true},
                                    {"read_only", view->read_only || !generation->compatible},
                                    {"embedding_configured", true},
                                    {"last_error", ""},
                                    {"counts",
                                     {{"fact_count", counts->facts},
                                      {"case_count", counts->cases},
                                      {"topic_count", counts->topics},
                                      {"pending_embeddings", counts->pending},
                                      {"failed_embeddings", counts->failed},
                                      {"ready_embeddings", counts->ready},
                                      {"stale_embeddings", counts->stale}}}});
            }
        } else
            wire_json::put(&unavailable, "active_provider", "Provider has no inventory projection");
    }
    return Json{{"l1_count", view->turns ? Json(*view->turns) : Json(nullptr)},
                {"l2_count", 0},
                {"active_l3_provider", view->active.empty() ? Json(nullptr) : Json(view->active)},
                {"available_l3_providers", std::exchange(view->mounted, {})},
                {"active_provider", transfer::move(active)},
                {"diagnostics",
                 {{"observed_at", transfer::move(timestamp)},
                  {"source", "resident"},
                  {"partial", !unavailable.empty()},
                  {"unavailable_sections", transfer::move(unavailable)}}}};
}
inline NativeToolSpec declaration(Observe observe, std::string root) {
    std::string alias = "inspect_memory_state";
    auto description =
        "Inspect memory hub state, L1/L2 counts and active provider availability together.";
    ir::Json schema{
        {"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}};
    auto prepare =
        NativeToolPreparation{[observe = transfer::move(observe), root = transfer::move(root)](
                                  ToolCallRequest request) -> NativeToolWork {
            auto view = observe();
            auto handler = observation_handler(
                "memory", "inspect_memory_state",
                [capture = ff_static::pending(transfer::move(view)),
                 path = ff_static::pending(root)](std::string stamp) mutable {
                    return present(capture.steal(), path.steal(), transfer::move(stamp));
                });
            return [handler = transfer::move(handler),
                    pending = ff_static::pending(transfer::move(request))]() mutable {
                auto outcome = handler(pending.steal());
                if (auto* reply = std::get_if<ToolCallResult>(&outcome);
                    reply && reply->result.value.ok)
                    reply->result.value.content.insert(0, "Memory hub:\n");
                return outcome;
            };
        }};
    NativeToolSpec tool{ToolSchedule::serial,
                        {alias, description, transfer::move(schema)},
                        "intro_module_memory_show",
                        "memory",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"inspect", "memory", "state"},
        .alias_action = {"inspect"},
        .objects = {"state", "states", "hub", "module", "manager", "backend", "backends"},
        .vocabulary = {"status", "show", "get", "check", "active", "current", "selected",
                       "provider", "health"},
        .purpose = {"inspect", "memory", "hub", "state", "l1", "l2", "counts", "active", "provider",
                    "availability", "together"},
        .primary = {"inspect"}};
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    tool.discovery.emplace(NativeDiscovery{
        "memory",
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
          "Diagnosing memory system health — provider count, active provider, record counts. Backend maintenance uses the official pal memory CLI; inspect providers there when no active backend is available."},
         {"do_not_use_when", "Recalling specific memories (use recall_memory)."}}});
    return tool;
}
}
