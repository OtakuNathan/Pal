#pragma once
#include "pal_native/utf8_whitespace.hpp"
#include "pal_native/utf8_validate.hpp"
#include "../persistence/format.hpp"
#include "../persistence/archive_json.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <map>

namespace pal::native_v1::control {
// The channel edge supplies language-normalized scalar spellings only.
// These are identity facts, not model metadata, credentials or permission.
struct ScopeField {
    std::string key, text;
};
struct ScopeScalar {
    std::string key, ascii;
};
struct ScopeInput {
    std::string endpoint;
    std::vector<ScopeField> target, payload;
    // Requested only when no explicit or named identity applies.
    std::optional<std::vector<ScopeScalar>> fallback;
};
enum class ScopeCode { ok, invalid, digest, needs_scalars };
struct ScopeResult {
    ScopeCode code;
    std::string scope;
};
inline constexpr std::array<std::string_view, 2> explicit_scope_keys{"control_scope_key",
                                                                     "scope_key"};
inline constexpr std::array<std::string_view, 6> identity_scope_keys{
    "conversation_id", "session_id", "room_id", "channel_id", "user_id", "account_id"};
inline constexpr std::array<std::string_view, 5> transient_scope_keys{
    "request_id", "message_id", "callback_id", "interaction_id", "event_id"};
inline std::string scope_piece(std::string_view text) {
    auto [start, length] = utf8::trim_extent(text);
    text = text.substr(start, length);
    std::string output;
    std::size_t scalars = 0;
    bool space = false;
    for (std::size_t pos = 0; pos < text.size() && scalars < 160;) {
        auto begin = pos;
        if (utf8::consume_whitespace(text, pos)) {
            if (!space) {
                output += '_';
                ++scalars;
            }
            space = true;
        } else {
            output.append(text.substr(begin, pos - begin));
            space = false;
            ++scalars;
        }
    }
    return output;
}
using ScopeMap = std::map<std::string, ScopeField, std::less<>>;
inline std::optional<ScopeMap> scope_mapping(std::vector<ScopeField> fields) {
    ScopeMap map;
    for (auto& field : fields) {
        if (!utf8::valid_utf8(field.key) || !utf8::valid_utf8(field.text))
            return {};
        auto key = field.key;
        if (!map.emplace(std::move(key), std::move(field)).second)
            return {};
    }
    return map;
}
inline ScopeResult derive_scope(ScopeInput input) {
    if (!utf8::valid_utf8(input.endpoint))
        return {ScopeCode::invalid, {}};
    auto target = scope_mapping(std::move(input.target));
    auto payload = scope_mapping(std::move(input.payload));
    if (!target || !payload)
        return {ScopeCode::invalid, {}};
    for (auto key : explicit_scope_keys) {
        auto found = target->find(key);
        if (found != target->end()) {
            auto explicit_value = scope_piece(found->second.text);
            if (!explicit_value.empty())
                return {ScopeCode::ok, std::move(explicit_value)};
        }
    }
    for (auto& [key, value] : *payload)
        target->insert_or_assign(key, std::move(value));
    std::string identity;
    for (auto key : identity_scope_keys) {
        auto found = target->find(key);
        if (found == target->end())
            continue;
        auto piece = scope_piece(found->second.text);
        if (piece.empty())
            continue;
        if (!identity.empty())
            identity += ',';
        identity += key;
        identity += '=';
        identity += piece;
    }
    if (identity.empty()) {
        if (!input.fallback)
            return {ScopeCode::needs_scalars, {}};
        std::map<std::string, std::string, std::less<>> scalars;
        for (auto& scalar : *input.fallback) {
            if (std::ranges::find(transient_scope_keys, scalar.key) != transient_scope_keys.end())
                continue;
            if (!utf8::valid_utf8(scalar.key) ||
                std::ranges::any_of(scalar.ascii,
                                    [](unsigned char c) { return c < 0x20 || c > 0x7e; }))
                return {ScopeCode::invalid, {}};
            // Validate only the scalar spelling; do not decode its opaque
            // numeric or escaped Unicode contents into another value.
            std::size_t end = 0;
            if (scalar.ascii.empty() || scalar.ascii.front() == '{' ||
                scalar.ascii.front() == '[' || scalar.ascii == "null" ||
                !persistence::archive_json::value_end(scalar.ascii, end) ||
                end != scalar.ascii.size())
                return {ScopeCode::invalid, {}};
            if (!scalars.emplace(std::move(scalar.key), std::move(scalar.ascii)).second)
                return {ScopeCode::invalid, {}};
        }
        std::string canonical = "{";
        bool first = true;
        for (auto& [key, value] : scalars) {
            if (!first)
                canonical += ',';
            first = false;
            canonical += nlohmann::ordered_json(key).dump(-1, ' ', true);
            canonical += ':';
            canonical += value;
        }
        canonical += '}';
        if (first)
            identity = "default";
        else {
            auto digest = persistence::sha256(
                {reinterpret_cast<unsigned char const*>(canonical.data()), canonical.size()});
            if (!digest.failure.ok())
                return {ScopeCode::digest, {}};
            identity = "target=" + persistence::hex(digest.value).substr(0, 16);
        }
    }
    auto endpoint = scope_piece(input.endpoint);
    return {
        ScopeCode::ok,
        "channel:" + (endpoint.empty() ? std::string("unknown_endpoint") : std::move(endpoint)) +
            ":" + identity};
}
}
