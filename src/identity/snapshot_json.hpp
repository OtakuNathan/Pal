#pragma once
#include <utility>
#include "projection.hpp"
#include "pal_native/drain.hpp"
#include "pal_native/json_values.hpp"

namespace pal::native_v1::identity {
namespace snapshot_json_detail {
using Json = nlohmann::ordered_json;
inline bool valid(std::optional<std::string> const* text) {
    return !*text || ir::valid_utf8(**text);
}
inline std::optional<std::string> persona_json(std::optional<Persona> value) {
    if (!value)
        return "null";
    auto p = *transfer::move(value);
    if (!ir::valid_utf8(p.id) || !ir::valid_utf8(p.name) || !ir::valid_utf8(p.language) ||
        !valid(&p.vibe) || !valid(&p.tone))
        return {};
    for (std::string_view policy : p.policies)
        if (!ir::valid_utf8(policy))
            return {};
    return Json{{"persona_id", std::exchange(p.id, {})},
                {"display_name", std::exchange(p.name, {})},
                {"language", std::exchange(p.language, {})},
                {"vibe", p.vibe ? Json(std::exchange(*p.vibe, {})) : Json(nullptr)},
                {"tone", p.tone ? Json(std::exchange(*p.tone, {})) : Json(nullptr)},
                {"core_policy", transfer::move(p).policies}}
        .dump();
}
inline std::optional<std::string> preferences_json(std::optional<Preferences> value) {
    if (!value)
        return "null";
    auto p = *transfer::move(value);
    if (!ir::valid_utf8(p.id) || !valid(&p.style) || !valid(&p.timezone))
        return {};
    auto out =
        Json{{"preference_id", std::exchange(p.id, {})},
             {"style_preference", p.style ? Json(std::exchange(*p.style, {})) : Json(nullptr)},
             {"timezone", p.timezone ? Json(std::exchange(*p.timezone, {})) : Json(nullptr)}}
            .dump();
    out.pop_back();
    out += ",\"preferences_blob\":{";
    bool first = true;
    // The profile codec already validated these legacy JSON spans, including
    // integer spellings beyond uint64. Do not round them through a double or
    // substitute their human prompt display strings for the actual values.
    for (auto entry : transfer::Drain{transfer::move(p).entries}) {
        if (!ir::valid_utf8(entry.key))
            return {};
        if (!first)
            out += ',';
        first = false;
        out += Json(std::exchange(entry.key, {})).dump();
        out += ':';
        out += entry.encoded_value;
    }
    out += "}}";
    return out;
}
}
inline std::optional<std::string> snapshot_json(Snapshot snapshot) {
    bool has_persona = bool(snapshot.persona), has_preferences = bool(snapshot.preferences);
    auto persona = snapshot_json_detail::persona_json(std::exchange(snapshot.persona, {}));
    auto preferences = snapshot_json_detail::preferences_json(transfer::move(snapshot).preferences);
    if (!persona || !preferences)
        return {};
    std::string output = "{\"has_persona\":";
    output += has_persona ? "true" : "false";
    output += ",\"has_preferences\":";
    output += has_preferences ? "true" : "false";
    output += ",\"persona\":" + *persona + ",\"preferences\":" + *preferences + "}";
    return output;
}
}
