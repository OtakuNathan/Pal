#pragma once
#include "dialogue.hpp"
#include "tool_facet.hpp"
#include <pal_native/resident.hpp>

namespace pal::native_v1::bootstrap::core_observation {
struct Snapshot {
  View resident;
  std::optional<std::vector<std::string>> detached;
  DialogueStatus dialogue;
};
using Observe = std::function<std::optional<Snapshot>()>;

inline ir::Json render(Snapshot data, std::string timestamp) {
  auto view = std::move(data.resident);
  auto running = std::holds_alternative<Running>(view.phase);
  auto finalizing = std::holds_alternative<Finalizing>(view.phase);
  Lease current{};
  if(running) current = std::get<Running>(std::move(view.phase)).owner;
  else if(finalizing) current = std::get<Finalizing>(std::move(view.phase)).owner;
  ir::Json scheduler = {{"phase", running      ? "running"
                                  : finalizing ? "finalizing"
                                               : "idle"},
                        {"turn_id", current.turn_id},
                        {"turn_kind", (!running && !finalizing)        ? ""
                                      : current.kind == TurnKind::chat ? "chat"
                                                                       : "background"},
                        {"generation", current.generation},
                        {"barriers", view.barriers}};
  ir::Json unavailable = ir::Json::object();
  ir::Json history = {{"status", "unavailable"}};
  if(auto checkpoint = std::move(data.dialogue.history); checkpoint && checkpoint->code != MemoryCheckpointCode::wrong_owner) {
    history["archive_directory"] = std::move(checkpoint->directory);
    history["history_partition"] = "message_date";
    if(data.dialogue.history_timezone) history["history_timezone"] = std::move(*data.dialogue.history_timezone);
    else unavailable["resident_history.history_timezone"] = "archive timezone unavailable";
    if(checkpoint->sequence) history["saved_sequence"] = *checkpoint->sequence;
    else unavailable["resident_history.saved_sequence"] = "no confirmed checkpoint sequence";
    if(checkpoint->code != MemoryCheckpointCode::ok || checkpoint->archive_debt) history["status"] = "degraded";
    else if(checkpoint->sequence) history["status"] = *checkpoint->sequence ? "saved" : "none";
    if(checkpoint->archive_debt) history["archive_status"] = "pending";
    unavailable["resident_history.metrics"] = "write statistics, restore diagnostics and archive backlog counts unavailable";
  } else unavailable["resident_history"] = "checkpoint owner unavailable";
  if(!data.detached) unavailable["detached_modules"] = "module registry unavailable";
  return {
      {"mode", "default"},
      {"queued_events", view.pending_users + view.pending_owner_events},
      {"active_turns", data.dialogue.active_turns},
      {"scheduler", std::move(scheduler)},
      {"detached_modules", data.detached ? ir::Json(*data.detached) : ir::Json(nullptr)},
      {"resident_history", std::move(history)},
      {"diagnostics",
       {{"observed_at", std::move(timestamp)}, {"source", "resident"}, {"partial", !unavailable.empty()}, {"unavailable_sections", std::move(unavailable)}}}};
}
inline NativeToolSpec declaration(Observe observe) {
  NativeToolSpec tool;
  tool.definition.name = "observe_core";
  tool.definition.input_schema = {{"type", "object"}, {"properties", ir::Json::object()}, {"additionalProperties", false}};
  tool.canonical = "intro_module_core_observe";
  tool.domain = "core";
  tool.definition.description = tool.summary = "Inspect core runtime state, queued events, active turns, detached modules.";
  tool.mode = execution::Mode::indirect;
  execution::search::Record rank;
  rank.alias = rank.lower_alias = tool.definition.name;
  rank.domain = tool.domain;
  rank.alias_words = {"observe", "core"};
  rank.alias_action = {"observe"};
  rank.objects = {"state", "states", "task", "tasks", "turn", "turns"};
  rank.vocabulary = {"status", "inspect", "show", "get", "check", "summary", "queue", "backlog", "state", "states", "task", "tasks", "turn", "turns"};
  rank.purpose = {"inspect", "core", "runtime", "state", "queued", "events", "active", "turns", "detached", "modules"};
  rank.primary = {"inspect"};
  rank.domain_base = {"inspect",  "core",   "runtime", "state",  "queued", "event",   "active", "turn",
                      "detached", "module", "task",    "status", "queue",  "backlog", "health"};
  tool.discovery = NativeDiscovery{
      "core",
      "introspection",
      "",
      std::move(rank),
      {{"tags", ir::Json::array()},
       {"execution",
        {{"effect_kind", "local_read"}, {"idempotency", "idempotent"}, {"lifecycle_access", "shared"}, {"paging", "supported"}, {"retry_policy", "automatic"}}},
       {"use_when",
        "Diagnosing core health: event backlog, stuck turns, or checking which modules are detached. Queue backlog and active turns are current workload observations. The mode label alone does not prove maintenance or draining; defer activation while Pal is busy."},
       {"do_not_use_when", "Checking control plane status (use pal control status). Checking execution tool count (use inspect_execution_state)."}}};
  tool.handler = [observe = std::move(observe)](ToolCallRequest request) -> ToolCallOutcome {
    ToolCallResult result;
    result.provider_id = "builtin:core";
    auto& value = result.result.value;
    value.call_id = std::move(request.call_id);
    value.name = std::move(request.tool_name);
    if(!request.arguments.is_object() || !request.arguments.empty()) {
      value.ok = false;
      value.status = "error";
      value.effect = ir::Effect::not_started;
      value.content = R"({"ok":false,"error":{"code":"invalid_arguments","message":"observe_core takes no arguments","retry":"correct_input"}})";
      result.receipt = InvocationReceipt{InvocationKind::rejected, ir::Effect::not_started, execution::Retry::correct_input};
    } else {
      auto snapshot = observe();
      auto timestamp = dialogue_timestamp();
      if(!snapshot || !timestamp) return Fault{FaultKind::unavailable, Extent::not_applied, "core observation unavailable"};
      value.content = render(std::move(*snapshot), std::move(*timestamp)).dump();
      value.ok = true;
      value.status = "ok";
      value.effect = ir::Effect::none;
      result.receipt = InvocationReceipt{InvocationKind::complete, ir::Effect::none};
    }
    result.result.structured_json = value.content;
    return result;
  };
  return tool;
}
}
