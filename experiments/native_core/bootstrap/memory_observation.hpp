#pragma once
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
        unavailable["l1_count"] = "Turn table unavailable";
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
                memory::embedding_identity::from_configuration(std::move(view->embedding));
            if (!target)
                return ObservationFailure{"memory_configuration_unavailable",
                                          "Embedding identity unavailable"};
            auto result =
                l3::inspect_generation(std::move(root), std::move(directory), std::move(target));
            if (auto* fault = std::get_if<l3::Fault>(&result)) {
                if (fault->stage == l3::Stage::binding || fault->stage == l3::Stage::close)
                    return ObservationFailure{"memory_binding_unconfirmed",
                                              "Memory inventory binding or close failed",
                                              fault->system ? fault->system : fault->sqlite};
                unavailable["active_provider"] = "Memory generation inventory unavailable";
            } else {
                auto& generation = std::get<l3::GenerationInventory>(result);
                if (generation.generation != view->generation)
                    return ObservationFailure{"memory_binding_changed", "Memory generation changed",
                                              ESTALE};
                auto const& counts = generation.counts;
                active = {{"provider_id", view->active},
                          {"mounted", true},
                          {"read_only", view->read_only || !generation.compatible},
                          {"embedding_configured", true},
                          {"last_error", ""},
                          {"counts",
                           {{"fact_count", counts.facts},
                            {"case_count", counts.cases},
                            {"topic_count", counts.topics},
                            {"pending_embeddings", counts.pending},
                            {"failed_embeddings", counts.failed},
                            {"ready_embeddings", counts.ready},
                            {"stale_embeddings", counts.stale}}}};
            }
        } else
            unavailable["active_provider"] = "Provider has no inventory projection";
    }
    return Json{{"l1_count", view->turns ? Json(*view->turns) : Json(nullptr)},
                {"l2_count", 0},
                {"active_l3_provider", view->active.empty() ? Json(nullptr) : Json(view->active)},
                {"available_l3_providers", std::move(view->mounted)},
                {"active_provider", std::move(active)},
                {"diagnostics",
                 {{"observed_at", std::move(timestamp)},
                  {"source", "resident"},
                  {"partial", !unavailable.empty()},
                  {"unavailable_sections", std::move(unavailable)}}}};
}
inline NativeToolSpec declaration(Observe observe, std::string root) {
    NativeToolSpec tool;
    tool.definition.name = "inspect_memory_state";
    tool.canonical = "intro_module_memory_show";
    tool.domain = "memory";
    tool.mode = execution::Mode::indirect;
    tool.definition.description = tool.summary =
        "Inspect memory hub state, L1/L2 counts and active provider availability together.";
    tool.definition.input_schema = {
        {"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}};
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"inspect", "memory", "state"};
    rank.alias_action = rank.primary = {"inspect"};
    rank.objects = {"state", "states", "hub", "module", "manager", "backend", "backends"};
    rank.vocabulary = {"status",  "show",     "get",      "check", "active",
                       "current", "selected", "provider", "health"};
    rank.domain_base =
        rank.purpose = {"inspect", "memory", "hub",      "state",        "l1",      "l2",
                        "counts",  "active", "provider", "availability", "together"};
    tool.discovery = NativeDiscovery{
        "memory",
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
          "Diagnosing memory system health — provider count, active provider, record counts. Backend maintenance uses the official pal memory CLI; inspect providers there when no active backend is available."},
         {"do_not_use_when", "Recalling specific memories (use recall_memory)."}}};
    tool.handler = NativeToolPreparation{[observe = std::move(observe), root = std::move(root)](
                                             ToolCallRequest request) -> NativeToolWork {
        auto view = observe();
        return [view = std::move(view), root, request = std::move(request)]() mutable {
            auto handler =
                observation_handler("memory", "inspect_memory_state", [&](std::string stamp) {
                    return present(std::move(view), std::move(root), std::move(stamp));
                });
            auto outcome = handler(request);
            if (auto* reply = std::get_if<ToolCallResult>(&outcome);
                reply && reply->result.value.ok)
                reply->result.value.content = "Memory hub:\n" + reply->result.value.content;
            return outcome;
        };
    }};
    return tool;
}
}
