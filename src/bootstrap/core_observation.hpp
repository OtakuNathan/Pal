#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "dialogue.hpp"
#include "observation_tool.hpp"
#include <pal_native/resident.hpp>

namespace pal::native_v1::bootstrap::core_observation {
struct Snapshot {
    View resident;
    std::optional<std::vector<std::string>> detached;
    DialogueStatus dialogue;
};
using Observe = std::function<std::optional<Snapshot>()>;

inline ir::Json render(Snapshot data, std::string timestamp) {
    auto view = std::exchange(data.resident, {});
    auto running = std::holds_alternative<Running>(view.phase);
    auto finalizing = std::holds_alternative<Finalizing>(view.phase);
    auto current = running      ? std::get<Running>(std::exchange(view.phase, {})).owner
                   : finalizing ? std::get<Finalizing>(std::exchange(view.phase, {})).owner
                                : Lease{};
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
    if (auto checkpoint = std::exchange(data.dialogue.history, {});
        checkpoint && checkpoint->code != MemoryCheckpointCode::wrong_owner) {
        wire_json::put(&history, "archive_directory", std::exchange(checkpoint->directory, {}));
        wire_json::put(&history, "history_partition", "message_date");
        if (data.dialogue.history_timezone)
            wire_json::put(&history, "history_timezone",
                           std::exchange(*data.dialogue.history_timezone, {}));
        else
            wire_json::put(&unavailable, "resident_history.history_timezone",
                           "archive timezone unavailable");
        if (checkpoint->sequence)
            wire_json::put(&history, "saved_sequence", *checkpoint->sequence);
        else
            wire_json::put(&unavailable, "resident_history.saved_sequence",
                           "no confirmed checkpoint sequence");
        if (checkpoint->code != MemoryCheckpointCode::ok || checkpoint->archive_debt)
            wire_json::put(&history, "status", "degraded");
        else if (checkpoint->sequence)
            wire_json::put(&history, "status", *checkpoint->sequence ? "saved" : "none");
        if (checkpoint->archive_debt)
            wire_json::put(&history, "archive_status", "pending");
        wire_json::put(
            &unavailable, "resident_history.metrics",
            "write statistics, restore diagnostics and archive backlog counts unavailable");
    } else
        wire_json::put(&unavailable, "resident_history", "checkpoint owner unavailable");
    if (!data.detached)
        wire_json::put(&unavailable, "detached_modules", "module registry unavailable");
    return {{"mode", "default"},
            {"queued_events", view.pending_users + view.pending_owner_events},
            {"active_turns", data.dialogue.active_turns},
            {"scheduler", transfer::move(scheduler)},
            {"detached_modules", data.detached ? ir::Json(*data.detached) : ir::Json(nullptr)},
            {"resident_history", transfer::move(history)},
            {"diagnostics",
             {{"observed_at", transfer::move(timestamp)},
              {"source", "resident"},
              {"partial", !unavailable.empty()},
              {"unavailable_sections", transfer::move(unavailable)}}}};
}
inline NativeToolSpec declaration(Observe observe) {
    std::string alias = "observe_core";
    ir::Json schema{
        {"type", "object"}, {"properties", ir::Json::object()}, {"additionalProperties", false}};
    auto description = "Inspect core runtime state, queued events, active turns, detached modules.";
    auto prepare = observation_handler(
        "core", alias,
        [observe = transfer::move(observe)](std::string timestamp) -> ObservationPayload {
            auto snapshot = observe();
            if (!snapshot)
                return Fault{FaultKind::unavailable, Extent::not_applied,
                             "core observation unavailable"};
            return render(*transfer::move(snapshot), transfer::move(timestamp));
        });
    NativeToolSpec tool{ToolSchedule::serial,
                        {alias, description, transfer::move(schema)},
                        "intro_module_core_observe",
                        "core",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"observe", "core"},
        .alias_action = {"observe"},
        .objects = {"state", "states", "task", "tasks", "turn", "turns"},
        .vocabulary = {"status", "inspect", "show", "get", "check", "summary", "queue", "backlog",
                       "state", "states", "task", "tasks", "turn", "turns"},
        .purpose = {"inspect", "core", "runtime", "state", "queued", "events", "active", "turns",
                    "detached", "modules"},
        .primary = {"inspect"},
        .domain_base = {"inspect", "core", "runtime", "state", "queued", "event", "active", "turn",
                        "detached", "module", "task", "status", "queue", "backlog", "health"}};
    tool.discovery.emplace(NativeDiscovery{
        "core",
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
          "Diagnosing core health: event backlog, stuck turns, or checking which modules are detached. Queue backlog and active turns are current workload observations. The mode label alone does not prove maintenance or draining; defer activation while Pal is busy."},
         {"do_not_use_when",
          "Checking control plane status (use pal control status). Checking execution tool count (use inspect_execution_state)."}}});
    return tool;
}
}
