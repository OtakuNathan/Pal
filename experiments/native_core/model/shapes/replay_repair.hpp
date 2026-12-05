#pragma once
#include "pal_native/replay_repair.hpp"
#include <algorithm>

namespace pal::native_v1::model::shapes::repair {
inline bool truthy(ir::Json const& value) noexcept {
    if (value.is_null())
        return false;
    if (value.is_boolean())
        return value.get<bool>();
    if (value.is_number())
        return value.get<double>() != 0;
    if (value.is_string())
        return !value.get_ref<std::string const&>().empty();
    return !value.empty();
}
inline ir::Json const& field(ir::Json const& object, std::string_view key) noexcept {
    static const ir::Json absent;
    if (!object.is_object())
        return absent;
    auto found = object.find(key);
    return found == object.end() ? absent : *found;
}
inline bool retained(ir::Json const& item, std::string_view key,
                     std::vector<std::string> const& ids) {
    auto const& value = field(item, key);
    // Legacy portable replay coerced scalar identities to strings. Preserve
    // integer/boolean values from older accepted payloads; canonical current
    // providers emit strings. Never interpret a nested value as a call ID.
    if (!truthy(value))
        return false;
    if (value.is_string())
        return std::find(ids.begin(), ids.end(), value.get_ref<std::string const&>()) != ids.end();
    if (value.is_boolean())
        return std::find(ids.begin(), ids.end(), "True") != ids.end();
    if (value.is_number()) {
        auto identity = value.dump();
        return std::find(ids.begin(), ids.end(), identity) != ids.end();
    }
    return false;
}
inline ReplayRepairResult finish(ir::Replay source, ir::Json value) {
    if (value != source.payload) {
        if (!source.source_payload)
            source.source_payload = std::move(source.payload);
        source.payload = std::move(value);
    }
    return {ReplayRepairCode::ok, std::move(source)};
}
inline bool window(ir::Replay const& source) {
    auto const& marker = field(source.payload, "_pal_compaction");
    auto const& output = field(source.payload, "output");
    return marker.is_object() && field(marker, "version") == 1 && truthy(field(marker, "origin")) &&
           output.is_array() && !output.empty() &&
           std::all_of(output.begin(), output.end(),
                       [](auto const& item) { return item.is_object(); }) &&
           std::any_of(output.begin(), output.end(), [](auto const& item) {
               return field(item, "type") == "compaction" &&
                      truthy(field(item, "encrypted_content"));
           });
}
inline ReplayRepairResult sequence(ir::Replay source, std::vector<std::string> const& ids,
                                   std::string_view key, std::string_view kind,
                                   std::string_view id_key, bool supports_window = false) {
    if (!source.payload.is_object())
        return {};
    if (source.payload.contains("_pal_compaction")) {
        if (!supports_window || !window(source))
            return {};
        return {ReplayRepairCode::ok, std::move(source)};
    }
    auto value = source.payload;
    auto items = value.find(key);
    if (items != value.end()) {
        if (!items->is_array())
            return {};
        auto kept = ir::Json::array();
        for (auto& item : *items) {
            if (!item.is_object())
                return {};
            if (field(item, "type") != kind || retained(item, id_key, ids))
                kept.push_back(std::move(item));
        }
        *items = std::move(kept);
    }
    return finish(std::move(source), std::move(value));
}
inline ReplayRepairResult completion(ir::Replay source, std::vector<std::string> const& ids) {
    if (!source.payload.is_object() || source.payload.contains("_pal_compaction"))
        return {};
    auto value = source.payload;
    auto repair_message = [&](ir::Json& message) {
        if (!message.is_object())
            return false;
        auto calls = message.find("tool_calls");
        if (calls == message.end() || !calls->is_array())
            return true;
        auto kept = ir::Json::array();
        for (auto& call : *calls) {
            if (!call.is_object())
                return false;
            if (retained(call, "id", ids))
                kept.push_back(std::move(call));
        }
        if (kept.empty())
            message.erase(calls);
        else
            *calls = std::move(kept);
        return true;
    };
    if (auto messages = value.find("messages"); messages != value.end()) {
        if (!messages->is_array())
            return {};
        for (auto& message : *messages)
            if (!repair_message(message))
                return {};
    } else if (auto message = value.find("message");
               message != value.end() && !repair_message(*message))
        return {};
    return finish(std::move(source), std::move(value));
}
}
