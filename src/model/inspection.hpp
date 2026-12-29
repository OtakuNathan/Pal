#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/json_values.hpp"
#include "pal_native/model_usage_values.hpp"
#include <charconv>

namespace pal::native_v1::model::inspection {
struct Observation {
    std::vector<std::string> summaries;
    std::optional<std::string> selected, requested, applied, root;
    std::optional<usage::Snapshot> usage;
    bool pin_unavailable{};
};
inline ir::Json report(usage::Report row) {
    return {{"scope", "resident_process"},
            {"request_count", row.request_count},
            {"successful_request_count", row.successful_request_count},
            {"failed_request_count", row.failed_request_count},
            {"input_tokens", row.input_tokens},
            {"cached_input_tokens", row.cached_input_tokens},
            {"cache_write_input_tokens", row.cache_write_input_tokens},
            {"output_tokens", row.output_tokens},
            {"reasoning_tokens", row.reasoning_tokens},
            {"cost", row.cost},
            {"cost_complete", row.cost_complete},
            {"cost_unknown_attempt_count", row.cost_unknown_attempt_count},
            {"usage_reporting_rate", row.usage_reporting_rate},
            {"reported", row.reported},
            {"token_cache_ratio", row.token_cache_ratio},
            {"cache_partition_unknown_attempt_count", row.cache_partition_unknown_attempt_count},
            {"usage_anomaly", transfer::move(row).usage_anomaly}};
}
inline ir::Json text(std::optional<std::string> value) {
    return value ? ir::Json(*transfer::move(value)) : ir::Json(nullptr);
}
inline std::optional<ir::Json> render(Observation data, std::string timestamp) {
    ir::Json rows = ir::Json::array(), missing = ir::Json::object();
    ir::Json thinking = {{"available", false}, {"current", nullptr}}, total;
    std::optional<std::string> active;
    if (data.usage) {
        wire_json::replace(&total, report(std::exchange(data.usage->total, {})));
        wire_json::put(&total, "started_at", std::exchange(data.usage->started_at, {}));
    } else {
        wire_json::replace(&total, {{"scope", "resident_process"},
                                    {"status", "unavailable"},
                                    {"reason", "usage_source_unavailable"}});
        wire_json::put(&missing, "usage", "usage_source_unavailable");
    }
    for (auto summary = data.summaries.begin(); summary != data.summaries.end(); ++summary) {
        auto parsed = ir::parse_json(*summary);
        auto* source = std::get_if<ir::Json>(&parsed);
        if (!source || !source->is_object())
            return {};
        ir::Json row = ir::Json::object();
        // Only the public presentation fields are eligible, even if a future
        // catalogue adds additional data to the descriptor.
        for (auto key :
             {"endpoint_id", "model_id", "display_name", "provider", "wire_shape", "transport",
              "context_window", "max_output_tokens", "thinking_levels", "default_thinking_level",
              "supports_tools", "supports_streaming", "supports_vision", "priority", "enabled"}) {
            auto value = source->find(key);
            if (value == source->end())
                return {};
            wire_json::put(&row, key, std::exchange(*value, {}));
        }
        if (!row["endpoint_id"].is_string() || !row["thinking_levels"].is_array() ||
            !row["enabled"].is_boolean())
            return {};
        if (!row["enabled"].get<bool>())
            continue;
        auto id = row["endpoint_id"].get<std::string>();
        for (auto key : {"context_window", "max_output_tokens", "priority"}) {
            auto* value = &row[key];
            if (value->is_null())
                continue;
            auto* raw = value->get_ptr<std::string const*>();
            if (!raw)
                return {};
            std::int64_t n{};
            auto end = raw->data() + raw->size();
            auto converted = std::from_chars(raw->data(), end, n);
            if (converted.ec == std::errc::result_out_of_range)
                wire_json::put(&missing, id + "." + key, "exact decimal retained as text");
            else if (converted.ec != std::errc{} || converted.ptr != end)
                return {};
            else
                wire_json::replace(value, n);
        }
        if (row["default_thinking_level"].is_null())
            wire_json::put(&row, "default_thinking_level", "off");
        if (data.selected == id) {
            active.emplace(id);
            wire_json::replace(&thinking, {{"available", !row["thinking_levels"].empty()},
                                           {"current", text(data.requested)}});
            if (data.pin_unavailable)
                wire_json::put(&missing, "thinking.applied", "effort_pin_unavailable");
            else if (data.applied) {
                wire_json::put(&thinking, "requested", text(data.requested));
                wire_json::put(&thinking, "applied", *data.applied);
                wire_json::put(&thinking, "root_effort", text(data.root));
                wire_json::put(&thinking, "pending", data.requested != data.applied);
            }
        }
        wire_json::put(&row, "label", id + (data.selected == id ? " (active)" : ""));
        if (!data.usage)
            wire_json::put(&row, "usage", total);
        else {
            wire_json::put(&row, "usage",
                           {{"scope", "resident_process"},
                            {"status", "not_recorded"},
                            {"reason", "no_recorded_usage"}});
            for (auto usage = data.usage->by_endpoint.begin();
                 usage != data.usage->by_endpoint.end(); ++usage)
                if (usage->endpoint_id == id) {
                    wire_json::put(&row, "usage", report(std::exchange(*usage, {})));
                    break;
                }
        }
        rows.push_back(transfer::move(row));
    }
    ir::Json result = {{"configured_active_endpoint_id", text(data.selected)},
                       {"effective_primary_endpoint_id", text(active)},
                       {"endpoint_count", rows.size()},
                       {"endpoints", transfer::move(rows)},
                       {"usage", transfer::move(total)},
                       {"thinking", transfer::move(thinking)},
                       {"diagnostics",
                        {{"observed_at", transfer::move(timestamp)},
                         {"source", "resident"},
                         {"partial", !missing.empty()},
                         {"unavailable_sections", transfer::move(missing)}}}};
    if (ir::validate_wire_json(&result))
        return {};
    return result;
}
}
