#pragma once
#include "observation_tool.hpp"

namespace pal::native_v1::bootstrap::model_observation {
using Observe = std::function<std::variant<ModelObservation, DialogueFault>()>;
inline NativeToolSpec declaration(Observe observe) {
    NativeToolSpec tool;
    tool.definition.name = "inspect_llm";
    tool.definition.input_schema = {
        {"type", "object"}, {"properties", ir::Json::object()}, {"additionalProperties", false}};
    tool.canonical = "intro_module_llm_inspect";
    tool.domain = "llm";
    tool.definition.description = tool.summary =
        "Inspect the LLM runtime and all loaded enabled endpoints, their capabilities, limits, current thinking and process usage in one call. The selected endpoint is labelled (active).";
    tool.mode = execution::Mode::indirect;
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"inspect", "llm"};
    rank.alias_action = rank.primary = {"inspect"};
    rank.objects = {"model",       "models", "endpoint", "endpoints", "connection",
                    "connections", "token",  "tokens",   "usage",     "cost",
                    "cache",       "level",  "levels"};
    rank.vocabulary = {"list",     "status",    "state",  "current", "active",       "selected",
                       "show",     "get",       "check",  "info",    "information",  "metadata",
                       "thinking", "reasoning", "effort", "details", "capabilities", "context",
                       "window",   "limit",     "limits", "health"};
    rank.vocabulary.insert(rank.vocabulary.end(), rank.objects.begin(), rank.objects.end());
    rank.purpose = {"inspect",      "llm",      "runtime",  "loaded",   "enabled", "endpoints",
                    "capabilities", "limits",   "current",  "thinking", "process", "usage",
                    "call",         "selected", "endpoint", "labelled", "active"};
    rank.domain_base = rank.purpose;
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    rank.intents = {{{"view", "current", "model", "endpoint"}, {"view"}},
                    {{"list", "available", "model", "connections"}, {"list"}},
                    {{"inspect", "endpoint", "model", "capabilities", "limits"}, {"inspect"}},
                    {{"check", "active", "model", "token", "usage"}, {"check"}},
                    {{"查看当前模型和所有端点"}, {}}};
    for (auto const& intent : rank.intents)
        rank.intent_doc.insert(rank.intent_doc.end(), intent.words.begin(), intent.words.end());
    tool.discovery = NativeDiscovery{
        "llm",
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
          "Checking the current model, listing endpoints, or diagnosing model capabilities and token/cost/cache accounting. Takes no arguments and always returns the same snapshot. Statistics cover the resident process, not the current turn or account balance."},
         {"do_not_use_when",
          "Switching endpoints or changing thinking settings; selection is user-controlled through /model. This passive snapshot does not probe endpoint connectivity."}}};
    tool.handler = observation_handler(
        tool.domain, tool.definition.name,
        [observe = std::move(observe)](std::string timestamp) -> ObservationPayload {
            auto snapshot = observe();
            if (auto* error = std::get_if<DialogueFault>(&snapshot))
                return Fault{FaultKind::unavailable, Extent::not_applied,
                             "model observation unavailable, dialogue code " +
                                 std::to_string(static_cast<int>(error->code))};
            auto payload = model::inspection::render(
                std::get<ModelObservation>(std::move(snapshot)), std::move(timestamp));
            if (!payload)
                return Fault{FaultKind::unavailable, Extent::not_applied,
                             "invalid public model catalogue"};
            return std::move(*payload);
        });
    return tool;
}
}
