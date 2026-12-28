#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "observation_tool.hpp"

namespace pal::native_v1::bootstrap::model_observation {
using Observe = std::function<std::variant<ModelObservation, DialogueFault>()>;
inline NativeToolSpec declaration(Observe observe) {
    std::string alias = "inspect_llm";
    ir::Json schema{
        {"type", "object"}, {"properties", ir::Json::object()}, {"additionalProperties", false}};
    auto description =
        "Inspect the LLM runtime and all loaded enabled endpoints, their capabilities, limits, current thinking and process usage in one call. The selected endpoint is labelled (active).";
    auto prepare = observation_handler(
        "llm", alias,
        [observe = transfer::move(observe)](std::string timestamp) -> ObservationPayload {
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
          "Checking the current model, listing endpoints, or diagnosing model capabilities and token/cost/cache accounting. Takes no arguments and always returns the same snapshot. Statistics cover the resident process, not the current turn or account balance."},
         {"do_not_use_when",
          "Switching endpoints or changing thinking settings; selection is user-controlled through /model. This passive snapshot does not probe endpoint connectivity."}}});
    return tool;
}
}
