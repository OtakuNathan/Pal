#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "pal_native/json_values.hpp"
#include <algorithm>
#include <set>

namespace pal::native_v1::model {
namespace binding_descriptor {
inline bool recognized(std::string_view value) noexcept {
    constexpr std::string_view levels[] = {"off",  "minimal", "low", "medium",
                                           "high", "xhigh",   "max"};
    return std::find(std::begin(levels), std::end(levels), value) != std::end(levels);
}
inline std::optional<std::vector<std::string>> vocabulary(ir::Json const* value,
                                                          bool require_nonempty) {
    if (!value->is_array() || (require_nonempty && value->empty()))
        return {};
    std::vector<std::string> items;
    items.reserve(value->size());
    std::set<std::string, std::less<>> seen;
    for (auto item = (*value).cbegin(); item != (*value).cend(); ++item) {
        if (!item->is_string())
            return {};
        auto level = item->get<std::string>();
        if (!recognized(level) || !seen.insert(level).second)
            return {};
        items.push_back(transfer::move(level));
    }
    return items;
}
}
// Generic contract validation only. The selected assembler remains the
// source of all model-specific vocabulary and transitions.
inline HostTypedBindingPolicyReply validate_binding_descriptor(HostBindingPolicyReply raw,
                                                               std::string shape) {
    using namespace binding_descriptor;
    HostTypedBindingPolicyReply result{raw.status, transfer::move(raw).value, {}, {}, {}};
    auto* policy = &result.value;
    auto* options = &policy->wire_options;
    if (!result.status || !policy->valid) {
        // No wire options are needed for a refused descriptor. Never serialize
        // potentially malformed values from an image that failed its contract.
        wire_json::replace(options, ir::Json::object());
        policy->cold.reset();
        return result;
    }
    auto refuse = [](HostTypedBindingPolicyReply rejected, std::string_view reason) {
        rejected.diagnostic.assign(reason);
        wire_json::replace(&rejected.value.wire_options, ir::Json::object());
        rejected.effort_allowed.reset();
        rejected.effort_append.clear();
        rejected.value.cold.reset();
        return rejected;
    };
    if (ir::validate_wire_json(options))
        return refuse(transfer::move(result), "invalid native model wire options");
    if (!options->is_object() || (policy->mode != "disabled" && policy->mode != "implicit" &&
                                  policy->mode != "hybrid" && policy->mode != "explicit")) {
        return refuse(transfer::move(result), "invalid native model endpoint policy");
    }
    auto allowed = options->find("effort_allowed_levels");
    if (allowed != options->end() && !allowed->is_null()) {
        auto parsed = vocabulary(&*allowed, true);
        if (!parsed) {
            return refuse(transfer::move(result), "invalid native model effort vocabulary");
        }
        result.effort_allowed.emplace(*transfer::move(parsed));
    }
    auto declared = options->find("effort_updates");
    auto append = options->find("effort_append_from");
    bool updates = declared != options->end() && declared->is_boolean() && declared->get<bool>();
    auto permitted = [choices = &result.effort_allowed](std::string_view level) {
        return !*choices || std::ranges::find(**choices, level) != (*choices)->end();
    };
    constexpr std::string_view bad_relation = "invalid native model effort transition policy";
    if ((declared != options->end() && !declared->is_boolean()) ||
        (append != options->end() && !append->is_object()) ||
        (append != options->end() && !append->empty()) != updates) {
        return refuse(transfer::move(result), bad_relation);
    }
    if (append != options->end()) {
        result.effort_append.reserve(append->size());
        for (auto it = append->begin(); it != append->end(); ++it) {
            auto bases = vocabulary(&it.value(), false);
            if (!recognized(it.key()) || !permitted(it.key()) || !bases ||
                !std::ranges::all_of(*bases, permitted)) {
                return refuse(transfer::move(result), bad_relation);
            }
            result.effort_append.emplace_back(it.key(), *transfer::move(bases));
        }
    }
    auto const* route = &policy->route;
    if ((!route->counter.empty() && route->counter != shape) || route->compact.empty()) {
        return refuse(transfer::move(result), "invalid native auxiliary route descriptor");
    }
    if (policy->cold) {
        auto const* cold = &*policy->cold;
        if (cold->base_url.empty() || !ir::valid_utf8(cold->base_url) ||
            !ir::valid_utf8(cold->access_profile) || !ir::valid_utf8(cold->replay_family) ||
            !cold->mount_options.is_object() || ir::validate_wire_json(&cold->mount_options) ||
            cold->history.scoped != cold->instructions[3] ||
            cold->history.root_instructions != cold->instructions[0] ||
            (cold->cache_turn_plan && policy->mode != "explicit") ||
            (cold->paid_carrier_capture && !cold->cache_turn_plan))
            return refuse(transfer::move(result), "invalid native cold binding descriptor");
    }
    // Only the typed fields cross the host boundary for these contracts.
    options->erase("effort_allowed_levels");
    options->erase("effort_append_from");
    return result;
}
}
