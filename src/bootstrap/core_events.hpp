#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>

namespace pal::native_v1::bootstrap {
// Resident lane only. Ports enqueue detached values, never invoke plugin handlers.
// Topics are open. Only stateful topics need projection rules.
using ObservationPort = std::function<bool(std::string)>;
class CoreEvents {
    using Json = ir::Json;
    Json state_{{"sleeping", false},
                {"turns", Json::array()},
                {"failures", Json::array()},
                {"safe_modes", Json::array()}};
    std::map<std::uint64_t, ObservationPort> ports_;
    std::uint64_t next_ = 0;

    // Each identity occurs once. Refreshing an active entry moves it to
    // the end. An identical last entry leaves the snapshot unchanged.
    bool update(Json const* event, bool opening, const char* key, const char* identity) {
        auto* items = &state_.at(key);
        for (auto it = items->begin(); it != items->end(); ++it) {
            if (it->at(identity) != event->at(identity))
                continue;
            if (opening && std::next(it) == items->end() && *it == *event)
                return false;
            items->erase(it);
            if (opening)
                items->push_back(*event);
            return true;
        }
        if (opening)
            items->push_back(*event);
        return opening;
    }

  public:
    std::uint64_t subscribe(ObservationPort port) {
        if (!port || !port(Json{{"topic", "runtime.snapshot"}, {"event", state_}}.dump()))
            return 0;
        ports_.emplace(++next_, transfer::move(port));
        return next_;
    }
    void unsubscribe(std::uint64_t id) {
        ports_.erase(id);
    }
    bool observed() const {
        return !ports_.empty();
    }
    void seed_model(Json model) {
        wire_json::put(&state_, "model", transfer::move(model));
    }
    void model_changed(Json model) {
        if (state_.contains("model") && state_.at("model") == model)
            return;
        fire("model.changed", Json::object(), transfer::move(model));
    }
    void fire(std::string topic, Json event, Json model) {
        const auto has_id = [value = &event](const char* key) {
            auto item = value->find(key);
            return item != value->end() && item->is_string() && *item != "";
        };
        if (topic.empty() || !ir::valid_utf8(topic) || topic == "runtime.snapshot" ||
            !event.is_object() || ir::validate_wire_json(&event) ||
            ((topic == "turn.start" || topic == "turn.end") && !has_id("turn_id")) ||
            ((topic == "failure.started" || topic == "failure.finished" ||
              topic == "failure.safe_mode_started" || topic == "failure.safe_mode_finished") &&
             !has_id("failure_id")) ||
            (topic == "memory.sleep" &&
             (!event.contains("sleeping") || !event["sleeping"].is_boolean()))) {
            std::fputs("invalid core observation rejected\n", stderr);
            return;
        }
        bool changed = false;
        if (topic == "turn.start" || topic == "turn.end")
            changed = update(&event, topic == "turn.start", "turns", "turn_id");
        else if (topic == "failure.started" || topic == "failure.finished")
            changed = update(&event, topic == "failure.started", "failures", "failure_id");
        else if (topic == "failure.safe_mode_started" || topic == "failure.safe_mode_finished")
            changed =
                update(&event, topic == "failure.safe_mode_started", "safe_modes", "failure_id");
        if (topic == "memory.sleep") {
            changed = state_["sleeping"] != event.at("sleeping");
            wire_json::put(&state_, "sleeping", event.at("sleeping"));
        }
        if ((topic == "turn.tool_call_before" || topic == "turn.tool_call_after") &&
            has_id("turn_id") && has_id("call_id")) {
            auto* turns = &state_.at("turns");
            for (auto turn = turns->begin(); turn != turns->end(); ++turn) {
                if (turn->at("turn_id") != event.at("turn_id"))
                    continue;
                if (topic == "turn.tool_call_before") {
                    wire_json::put(&*turn, "tool", event);
                    for (auto key : {"round", "tool_count"})
                        if (event.contains(key))
                            wire_json::put(&*turn, key, event.at(key));
                } else if (turn->contains("tool") &&
                           turn->at("tool").at("call_id") == event.at("call_id"))
                    turn->erase("tool");
                changed = true;
            }
        }
        if (!model.is_null()) {
            seed_model(transfer::move(model));
            changed = true;
        }
        if (ports_.empty())
            return;
        if ((topic == "turn.start" || topic == "turn.end" || topic == "turn.tool_call_before" ||
             topic == "turn.tool_call_after" || topic == "turn.tool_call_failed" ||
             topic == "model.changed") &&
            state_.contains("model") && state_.at("model").is_object())
            wire_json::put(&event, "model", state_.at("model"));
        Json frame{{"topic", transfer::move(topic)}, {"event", transfer::move(event)}};
        if (changed)
            wire_json::put(&frame, "state", state_);
        auto wire = frame.dump();
        for (auto entry = ports_.cbegin(); entry != ports_.cend(); ++entry)
            if (!entry->second(wire))
                std::fputs("core observation enqueue failed\n", stderr);
    }
    void fire(std::string topic, Json event) {
        return fire(transfer::move(topic), transfer::move(event), nullptr);
    }
};
}
