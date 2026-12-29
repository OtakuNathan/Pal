#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "observation_tool.hpp"

namespace pal::native_v1::bootstrap::model_observation {
using Observe = std::function<std::variant<ModelObservation, DialogueFault>()>;
inline NativeToolSpec declaration(Observe observe) {
    std::string alias = "inspect_llm";
    ir::Json schema{{"type", "object"},
                    {"properties",
                     {{"endpoint_id", {{"type", "string"}, {"minLength", 1}}},
                      {"all_endpoints", {{"type", "boolean"}}}}},
                    {"additionalProperties", false}};
    auto description =
        "Inspect LLM capabilities, limits and usage for the active endpoint by default. Set endpoint_id for one endpoint or all_endpoints=true to list all. Thinking and total usage are runtime-wide.";
    auto prepare = inspection_handler(
        "llm",
        [observe = transfer::move(observe)](ir::Json args,
                                            std::string timestamp) -> ObservationPayload {
            auto id = args.find("endpoint_id");
            auto all = args.find("all_endpoints");
            if (!args.is_object() ||
                args.size() != std::size_t(id != args.end()) + std::size_t(all != args.end()) ||
                (id != args.end() &&
                 (!id->is_string() || id->get_ptr<std::string const*>()->empty())) ||
                (all != args.end() && (!all->is_boolean() || (*all == true && id != args.end()))))
                return ObservationRejected{
                    "invalid_arguments",
                    "Use endpoint_id for one endpoint or all_endpoints=true for the catalogue."};
            auto snapshot = observe();
            if (auto* error = std::get_if<DialogueFault>(&snapshot))
                return Fault{FaultKind::unavailable, Extent::not_applied,
                             "model observation unavailable, dialogue code " +
                                 std::to_string(static_cast<int>(error->code))};
            auto payload = model::inspection::render(
                std::get<ModelObservation>(transfer::move(snapshot)), transfer::move(timestamp));
            if (!payload)
                return Fault{FaultKind::unavailable, Extent::not_applied,
                             "invalid public model catalogue"};
            if (all == args.end() || *all == false) {
                auto* selected =
                    id == args.end() ? &payload->at("effective_primary_endpoint_id") : &*id;
                auto* rows = &payload->at("endpoints");
                ir::Json filtered = ir::Json::array();
                for (auto row = rows->begin(); row != rows->end(); ++row)
                    if (row->at("endpoint_id") == *selected)
                        filtered.push_back(std::exchange(*row, {}));
                if (id != args.end() && filtered.empty())
                    return ObservationRejected{
                        "invalid_arguments",
                        "Unknown endpoint_id. Use all_endpoints=true to list enabled endpoints."};
                wire_json::replace(rows, transfer::move(filtered));
            }
            return *transfer::move(payload);
        });
    NativeToolSpec tool{ToolSchedule::serial,
                        {alias, description, transfer::move(schema)},
                        "intro_module_llm_inspect",
                        "llm",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"inspect", "llm"},
        .alias_action = {"inspect"},
        .objects = {"model", "models", "endpoint", "endpoints", "connection", "connections",
                    "token", "tokens", "usage", "cost", "cache", "level", "levels"},
        .vocabulary = {"list",     "status",    "state",  "current", "active",       "selected",
                       "show",     "get",       "check",  "info",    "information",  "metadata",
                       "thinking", "reasoning", "effort", "details", "capabilities", "context",
                       "window",   "limit",     "limits", "health"},
        .purpose = {"inspect", "llm", "runtime", "loaded", "enabled", "endpoints", "capabilities",
                    "limits", "current", "thinking", "process", "usage", "call", "selected",
                    "endpoint", "labelled", "active"},
        .primary = {"inspect"},
        .intents = {{{"view", "current", "model", "endpoint"}, {"view"}},
                    {{"list", "available", "model", "connections"}, {"list"}},
                    {{"inspect", "endpoint", "model", "capabilities", "limits"}, {"inspect"}},
                    {{"check", "active", "model", "token", "usage"}, {"check"}},
                    {{"查看当前模型和所有端点"}, {}}}};
    rank.vocabulary.insert(rank.vocabulary.end(), rank.objects.begin(), rank.objects.end());
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    for (std::size_t i = 0; i < rank.intents.size(); ++i)
        rank.intent_doc.insert(rank.intent_doc.end(), rank.intents[i].words.begin(),
                               rank.intents[i].words.end());
    tool.discovery.emplace(NativeDiscovery{
        "llm",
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
          "Checking the current model, listing endpoints, or diagnosing model capabilities and token/cost/cache accounting. Statistics cover the resident process, not the current turn or account balance."},
         {"do_not_use_when",
          "Switching endpoints or changing thinking settings; selection is user-controlled through /model. This passive snapshot does not probe endpoint connectivity."}}});
    return tool;
}
}
