#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "table_outcome.hpp"
#include "pal_native/json_values.hpp"
#include "prompt_context.hpp"
#include <algorithm>
#include <lease/lease.hpp>

namespace pal::native_v1::history {
// The endpoint owner resolves aliases and replay compatibility. L1 only compares
// these approved identities against durable metadata on its current records.
struct EffortRoute {
    std::string model, shape, origin;
    std::vector<std::string> endpoints;
    template <class Marker> bool matches_binding(Marker const* marker) const noexcept {
        return marker->model_id == model && marker->wire_shape == shape &&
               (marker->route_origin.empty() || marker->route_origin == origin) &&
               std::find(endpoints.begin(), endpoints.end(), marker->endpoint_id) !=
                   endpoints.end();
    }
    bool matches(ir::EffortUpdate const* marker) const noexcept {
        return matches_binding(marker);
    }
    bool matches(ir::EffortBindingIdentity const* marker) const noexcept {
        return matches_binding(marker);
    }
    bool matches(ir::Json const* marker) const noexcept {
        if (!marker->is_object())
            return false;
        auto string = [marker](std::string_view key) {
            return prompt_context::field(marker, key)->get_ptr<std::string const*>();
        };
        auto m = string("model_id"), s = string("wire_shape"), e = string("endpoint_id");
        if (!m || !s || !e || *m != model || *s != shape)
            return false;
        if (prompt_context::truth(marker, "route_origin")) {
            auto o = string("route_origin");
            if (!o || *o != origin)
                return false;
        }
        return std::find(endpoints.begin(), endpoints.end(), *e) != endpoints.end();
    }
    template <class Result, class Read>
    inline Result read_window_effort(ir::Message const* message, Read read) const {
        if (!message->replay)
            return {};
        auto const* payload = &message->replay->payload;
        auto window = payload->find("_pal_compaction");
        if (window == payload->end())
            return {};
        if (!window->is_object())
            return {{TableCode::schema, "invalid effort replay window"}};
        auto const* pin = prompt_context::field(&*window, "pal_effort_pin");
        return matches(pin) ? read(pin) : Result{};
    }
};
using EffortRouteRead = lease::access::shared_access<EffortRoute const>;
struct GenerationEffort {
    EffortRoute route;
    std::string incarnation;
    std::uint64_t generation;
    std::vector<std::string> levels;
    bool supports_updates;
};
struct EffortPolicy {
    EffortRoute route;
    std::string incarnation;
    std::uint64_t generation;
    std::string desired;
    std::vector<std::string> levels, append_from;
    bool supports_updates;
    bool valid() const noexcept {
        auto allowed = [this](std::string_view level) {
            return std::find(levels.begin(), levels.end(), level) != levels.end();
        };
        return !route.endpoints.empty() && allowed(desired) &&
               (supports_updates || append_from.empty()) &&
               std::all_of(append_from.begin(), append_from.end(), allowed) &&
               ir::valid_utf8(route.model) && ir::valid_utf8(route.shape) &&
               ir::valid_utf8(route.origin) && ir::valid_utf8(route.endpoints.front()) &&
               ir::valid_utf8(incarnation) && ir::valid_utf8(desired);
    }
    static bool contains(std::vector<std::string> const* levels, ir::Json const* level) noexcept {
        auto text = level->get_ptr<std::string const*>();
        return text && std::find(levels->begin(), levels->end(), *text) != levels->end();
    }
};
struct EffortRead {
    TableOutcome outcome{};
    std::optional<ir::Json> pin{};
};
template <class RetainedUpdate>
[[nodiscard]] inline TableOutcome plan_opening_effort(EffortPolicy const* policy, EffortRead prior,
                                                      RetainedUpdate retained_update,
                                                      ir::Json* metadata, ir::Message* message) {
    auto const* route = &policy->route;
    if (!policy->valid())
        return {TableCode::schema, "invalid opening effort policy"};
    if (!prior.outcome)
        return prior.outcome;
    auto epoch = ir::Json::array({policy->incarnation, policy->generation});
    if (prior.pin) {
        auto old_epoch = prior.pin->find("epoch");
        if (old_epoch != prior.pin->end() && !old_epoch->is_array() && !old_epoch->is_object() &&
            !old_epoch->is_string())
            return {TableCode::schema, "invalid prior effort epoch"};
    }
    if (prior.pin &&
        !submission_detail::json_equal((prompt_context::field(&*prior.pin, "epoch")), &epoch)) {
        if (!policy->supports_updates)
            prior.pin.reset();
        else {
            auto retained = retained_update(true);
            if (!retained.outcome)
                return retained.outcome;
            if (!retained.seen) {
                auto effective = prior.pin->find("effective");
                if (effective == prior.pin->end())
                    return {TableCode::schema, "missing prior effective effort"};
                auto value = *effective;
                wire_json::put(&*prior.pin, "base", transfer::move(value));
            }
            if (!prior.pin->contains("base"))
                return {TableCode::schema, "missing prior root effort"};
            if (!EffortPolicy::contains(&policy->append_from, &((*prior.pin)["base"]))) {
                // The broader query includes real updates. A negative result already proves their absence.
                if (retained.seen) {
                    auto narrowed = retained_update(false);
                    if (!narrowed.outcome)
                        return narrowed.outcome;
                    if (!narrowed.seen)
                        prior.pin.reset();
                } else
                    prior.pin.reset();
            }
        }
    }
    ir::Json base = policy->desired, effective = policy->desired;
    if (prior.pin) {
        if (!prior.pin->contains("base"))
            return {TableCode::schema, "missing prior root effort"};
        if (EffortPolicy::contains(&policy->levels, &((*prior.pin)["base"]))) {
            if (!prior.pin->contains("effective"))
                return {TableCode::schema, "missing prior effective effort"};
            wire_json::replace(&base, std::exchange((*prior.pin)["base"], {}));
            wire_json::replace(&effective, std::exchange((*prior.pin)["effective"], {}));
        }
    }
    ir::Json pin = {{"endpoint_id", route->endpoints.front()},
                    {"model_id", route->model},
                    {"wire_shape", route->shape}};
    if (!route->origin.empty())
        wire_json::put(&pin, "route_origin", route->origin);
    if (effective != policy->desired && EffortPolicy::contains(&policy->append_from, &base)) {
        if (message->controls.has_effort() || message->metadata.contains("pal_effort_update"))
            return {TableCode::schema, "duplicate opening effort event"};
        message->controls.effort.emplace<ir::EffortUpdate>(ir::EffortUpdate{
            route->endpoints.front(), route->model, route->shape, policy->desired, route->origin});
        wire_json::replace(&effective, policy->desired);
    }
    wire_json::put(&pin, "epoch", transfer::move(epoch));
    wire_json::put(&pin, "base", transfer::move(base));
    wire_json::put(&pin, "effective", transfer::move(effective));
    wire_json::put(metadata, "pal_effort_pin", transfer::move(pin));
    return {};
}

}
