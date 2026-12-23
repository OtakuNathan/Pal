#pragma once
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

  public:
    std::uint64_t subscribe(ObservationPort port) {
        if (!port || !port(Json{{"topic", "runtime.snapshot"}, {"event", state_}}.dump()))
            return 0;
        ports_.emplace(++next_, std::move(port));
        return next_;
    }
    void unsubscribe(std::uint64_t id) {
        ports_.erase(id);
    }
    bool observed() const {
        return !ports_.empty();
    }
    void seed_model(Json model) {
        state_["model"] = std::move(model);
    }
    void model_changed(Json model) {
        if (state_.contains("model") && state_.at("model") == model)
            return;
        fire("model.changed", Json::object(), std::move(model));
    }
    void fire(std::string topic, Json event, Json model = nullptr) {
        const auto has_id = [&](const char* key) {
            return event.contains(key) && event[key].is_string() && event[key] != "";
        };
        if (topic.empty() || !ir::valid_utf8(topic) || topic == "runtime.snapshot" ||
            !event.is_object() || ir::validate_wire_json(event) ||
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
        auto update = [&](std::string_view start, std::string_view end, const char* key,
                          const char* identity) {
            if (topic != start && topic != end)
                return;
            auto& items = state_[key];
            auto old = items;
            items.erase(std::remove_if(items.begin(), items.end(),
                                       [&](auto const& item) {
                                           return item.at(identity) == event.at(identity);
                                       }),
                        items.end());
            if (topic == start)
                items.push_back(event);
            changed = old != items;
        };
        update("turn.start", "turn.end", "turns", "turn_id");
        update("failure.started", "failure.finished", "failures", "failure_id");
        update("failure.safe_mode_started", "failure.safe_mode_finished", "safe_modes",
               "failure_id");
        if (topic == "memory.sleep") {
            changed = state_["sleeping"] != event.at("sleeping");
            state_["sleeping"] = event.at("sleeping");
        }
        if ((topic == "turn.tool_call_before" || topic == "turn.tool_call_after") &&
            has_id("turn_id") && has_id("call_id")) {
            for (auto& turn : state_["turns"]) {
                if (turn.at("turn_id") != event.at("turn_id"))
                    continue;
                if (topic == "turn.tool_call_before") {
                    turn["tool"] = event;
                    for (auto key : {"round", "tool_count"})
                        if (event.contains(key))
                            turn[key] = event.at(key);
                } else if (turn.contains("tool") &&
                           turn.at("tool").at("call_id") == event.at("call_id"))
                    turn.erase("tool");
                changed = true;
            }
        }
        if (!model.is_null()) {
            seed_model(std::move(model));
            changed = true;
        }
        if (ports_.empty())
            return;
        if ((topic == "turn.start" || topic == "turn.end" || topic == "turn.tool_call_before" ||
             topic == "turn.tool_call_after" || topic == "turn.tool_call_failed" ||
             topic == "model.changed") &&
            state_.contains("model") && state_.at("model").is_object())
            event["model"] = state_.at("model");
        Json frame{{"topic", std::move(topic)}, {"event", std::move(event)}};
        if (changed)
            frame["state"] = state_;
        auto wire = frame.dump();
        for (auto const& entry : ports_)
            if (!entry.second(wire))
                std::fputs("core observation enqueue failed\n", stderr);
    }
};
}
