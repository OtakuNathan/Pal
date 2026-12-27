#pragma once
#include <span>
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "pal_native/replay_repair.hpp"
#include <algorithm>

namespace pal::native_v1::model::shapes::repair {
inline bool truthy(ir::Json const* value) noexcept {
    if (value->is_null())
        return false;
    if (value->is_boolean())
        return value->get<bool>();
    if (value->is_number())
        return value->get<double>() != 0;
    if (value->is_string())
        return !value->get_ref<std::string const&>().empty();
    return !value->empty();
}
inline ir::Json const* field(ir::Json const* object, std::string_view key) noexcept {
    static const ir::Json absent;
    if (!object->is_object())
        return &absent;
    auto found = object->find(key);
    return found == object->end() ? &absent : &*found;
}
inline bool retained(ir::Json const* item, std::string_view key, std::span<std::string const> ids) {
    auto const* value = field(item, key);
    // Legacy portable replay coerced scalar identities to strings. Preserve
    // integer/boolean values from older accepted payloads; canonical current
    // providers emit strings. Never interpret a nested value as a call ID.
    if (!truthy(value))
        return false;
    if (value->is_string())
        return std::find(ids.begin(), ids.end(), value->get_ref<std::string const&>()) != ids.end();
    if (value->is_boolean())
        return std::find(ids.begin(), ids.end(), "True") != ids.end();
    if (value->is_number()) {
        auto identity = value->dump();
        return std::find(ids.begin(), ids.end(), identity) != ids.end();
    }
    return false;
}
inline ReplayRepairResult finish(ir::Replay source, ir::Json value) {
    if (value != source.payload) {
        if (!source.source_payload)
            source.source_payload.emplace(std::exchange(source.payload, {}));
        wire_json::replace(&source.payload, transfer::move(value));
    }
    return {ReplayRepairCode::ok, transfer::move(source)};
}
inline bool window(ir::Replay const* source) {
    auto const* marker = field(&source->payload, "_pal_compaction");
    auto const* output = field(&source->payload, "output");
    if (!marker->is_object() || *field(marker, "version") != 1 ||
        !truthy(field(marker, "origin")) || !output->is_array() || output->empty())
        return false;
    bool compact = false;
    for (auto item = output->cbegin(); item != output->cend(); ++item) {
        if (!item->is_object())
            return false;
        if (*field(&*item, "type") == "compaction" && truthy(field(&*item, "encrypted_content")))
            compact = true;
    }
    return compact;
}
inline ReplayRepairResult sequence(ir::Replay source, std::span<std::string const> ids,
                                   std::string_view key, std::string_view kind,
                                   std::string_view id_key, bool supports_window = false) {
    if (!source.payload.is_object())
        return {};
    if (source.payload.contains("_pal_compaction")) {
        if (!supports_window || !window(&source))
            return {};
        return {ReplayRepairCode::ok, transfer::move(source)};
    }
    auto value = source.payload;
    auto items = value.find(key);
    if (items != value.end()) {
        if (!items->is_array())
            return {};
        auto kept = ir::Json::array();
        for (auto item = (*items).begin(); item != (*items).end(); ++item) {
            if (!item->is_object())
                return {};
            if (*field(&*item, "type") != kind || retained(&*item, id_key, ids))
                kept.push_back(std::exchange(*item, {}));
        }
        wire_json::replace(&*items, transfer::move(kept));
    }
    return finish(transfer::move(source), transfer::move(value));
}
inline ReplayRepairResult completion(ir::Replay source, std::span<std::string const> ids) {
    if (!source.payload.is_object() || source.payload.contains("_pal_compaction"))
        return {};
    auto value = source.payload;
    auto repair_message = [ids](ir::Json* message) {
        if (!message->is_object())
            return false;
        auto calls = message->find("tool_calls");
        if (calls == message->end() || !calls->is_array())
            return true;
        auto kept = ir::Json::array();
        for (auto call = (*calls).begin(); call != (*calls).end(); ++call) {
            if (!call->is_object())
                return false;
            if (retained(&*call, "id", ids))
                kept.push_back(std::exchange(*call, {}));
        }
        if (kept.empty())
            message->erase(calls);
        else
            wire_json::replace(&*calls, transfer::move(kept));
        return true;
    };
    if (auto messages = value.find("messages"); messages != value.end()) {
        if (!messages->is_array())
            return {};
        for (auto message = (*messages).begin(); message != (*messages).end(); ++message)
            if (!repair_message(&*message))
                return {};
    } else if (auto message = value.find("message");
               message != value.end() && !repair_message(&*message))
        return {};
    return finish(transfer::move(source), transfer::move(value));
}
}
