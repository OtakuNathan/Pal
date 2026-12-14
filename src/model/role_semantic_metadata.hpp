#pragma once
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pal::native_v1::model::role_metadata {
inline constexpr unsigned contract_version = 1;
enum class Code { ok, invalid_contract, invalid_scope, unknown_request_field };
struct Keys {
    bool valid = true;
    std::vector<std::string> values;
};
struct Prepare {
    bool valid = true;
    std::string scope, endpoint;
    Keys request;
    std::vector<Keys> messages;
};
struct Projection {
    Code code = Code::ok;
    std::vector<std::size_t> request;
    std::vector<std::vector<std::size_t>> messages;
    std::vector<std::pair<std::string, std::string>> overrides;
};
struct Field {
    std::string_view key;
    bool drop_bind, drop_prepare;
};
inline constexpr Field fields[] = {
#define PAL_ROLE_RPC_FIELD(key, bind, prepare) {key, bind, prepare},
#include "role_semantic_metadata_fields.def"
#undef PAL_ROLE_RPC_FIELD
};
inline constexpr Field const* find(std::string_view key) noexcept {
    for (auto const& field : fields)
        if (field.key == key)
            return &field;
    return nullptr;
}
inline constexpr bool drop_message(std::string_view key) noexcept {
    return key == "_pal_input_id" || key == "recovery_of" || key == "retry_note";
}

// The Manager's selected metadata vocabulary is a remote RPC boundary,
// not a compatibility test on local resident IR. Values never enter it.
inline Projection bind(Keys keys) {
    if (!keys.valid)
        return {Code::invalid_contract};
    Projection result;
    result.request.reserve(keys.values.size());
    for (std::size_t i = 0; i < keys.values.size(); ++i) {
        auto* field = find(keys.values[i]);
        if (!field || !field->drop_bind)
            result.request.push_back(i);
    }
    return result;
}
inline Projection prepare(Prepare value) {
    if (!value.valid || !value.request.valid || value.endpoint.empty())
        return {Code::invalid_contract};
    if (!value.scope.starts_with("bunshin:"))
        return {Code::invalid_scope};
    Projection result;
    result.request.reserve(value.request.values.size());
    for (std::size_t i = 0; i < value.request.values.size(); ++i) {
        auto* field = find(value.request.values[i]);
        if (!field)
            return {Code::unknown_request_field};
        if (!field->drop_prepare)
            result.request.push_back(i);
    }
    result.messages.reserve(value.messages.size());
    for (auto& message : value.messages) {
        if (!message.valid)
            return {Code::invalid_contract};
        std::vector<std::size_t> indices;
        indices.reserve(message.values.size());
        for (std::size_t i = 0; i < message.values.size(); ++i)
            if (!drop_message(message.values[i]))
                indices.push_back(i);
        result.messages.push_back(std::move(indices));
    }
    // Assignment scope and endpoint are trusted values supplied by the
    // existing admission owner. Worker-supplied versions cannot escape.
    result.overrides = {{"turn_id", value.scope},
                        {"artifact_turn_id", std::move(value.scope)},
                        {"preferred_endpoint_id", std::move(value.endpoint)},
                        {"endpoint_fallback_policy", "none"}};
    return result;
}
}
