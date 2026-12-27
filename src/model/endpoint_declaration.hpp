#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/endpoint_declaration_values.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/json_values.hpp"
#include "pal_native/request_policy_values.hpp"
#include "pal_native/text_trim.hpp"
#include <algorithm>
#include <set>

namespace pal::native_v1::model::endpoints {
namespace declarations {
using ::pal::native_v1::text::strip;
inline bool ascii_lower(char c) noexcept {
    return c >= 'a' && c <= 'z';
}
inline bool digit(char c) noexcept {
    return c >= '0' && c <= '9';
}
inline bool slug(std::string_view s) noexcept {
    return !s.empty() && ascii_lower(s.front()) &&
           std::ranges::all_of(s, [](char c) { return ascii_lower(c) || digit(c) || c == '_'; });
}
inline bool exact_nonempty(std::string_view value) {
    return !value.empty() && ir::valid_utf8(value) && strip(std::string(value)) == value &&
           std::ranges::none_of(value, [](unsigned char c) { return c < 32 || c == 127; });
}
inline bool image_name(std::string_view s) noexcept {
    return !s.empty() && s.size() <= 64 &&
           std::ranges::all_of(s, [](char c) { return ascii_lower(c) || digit(c) || c == '_'; });
}
inline bool replay_contract(std::string_view s) noexcept {
    return !s.empty() && s.size() <= 128 && std::ranges::all_of(s, [](char c) {
        return ascii_lower(c) || (c >= 'A' && c <= 'Z') || digit(c) || c == '_' || c == '.' ||
               c == ':' || c == '-';
    });
}
inline bool origin(std::string_view s) noexcept {
    return s.size() == 64 &&
           std::ranges::all_of(s, [](char c) { return digit(c) || (c >= 'a' && c <= 'f'); });
}
inline bool discovery(std::string_view key) noexcept {
    // Matches the stored LLMEndpointSpec discovery envelope, not a
    // provider-policy allowlist. Other members remain intact for the SO.
    return key == "context_length" || key == "supports_thinking" || key == "supports_tools" ||
           key == "supports_vision" || key == "catalog_extension";
}
inline std::optional<std::vector<std::string>> strings(std::string_view encoded, bool levels) {
    auto parsed = ir::parse_json(encoded);
    auto* value = std::get_if<ir::Json>(&parsed);
    if (!value)
        return {};
    if (value->is_null())
        return std::vector<std::string>{};
    if (!value->is_array())
        return {};
    std::vector<std::string> out;
    std::set<std::string, std::less<>> seen;
    for (auto item = (*value).cbegin(); item != (*value).cend(); ++item) {
        // The persisted repository already canonicalizes these declarations
        // into string arrays. A malformed manual edit is not a new policy.
        if (!item->is_string())
            return {};
        auto name = strip(item->get<std::string>());
        if (levels) {
            std::ranges::transform(name, name.begin(), [](char c) {
                return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            });
            if (!name.empty() && !policy::level_index(name))
                return {};
        }
        if (!name.empty() && seen.insert(name).second)
            out.push_back(transfer::move(name));
    }
    return out;
}
inline std::optional<ImageDeclaration> image(ir::Json const* value) {
    if (!value->is_object())
        return {};
    for (auto it = value->begin(); it != value->end(); ++it)
        if (it.key() != "assembly" && it.key() != "common_strategy" &&
            it.key() != "replay_contract" && it.key() != "features" && it.key() != "options")
            return {};
    auto assembly = value->find("assembly"), contract = value->find("replay_contract"),
         strategy = value->find("common_strategy");
    if (assembly == value->end() || !assembly->is_string() || contract == value->end() ||
        !contract->is_string() || (strategy != value->end() && !strategy->is_string()))
        return {};
    ImageDeclaration out{assembly->get<std::string>(),
                         strategy == value->end() ? "common_strategies"
                                                  : strategy->get<std::string>(),
                         contract->get<std::string>(),
                         {},
                         ir::Json::object()};
    if (!image_name(out.assembly) || !image_name(out.common_strategy) ||
        !replay_contract(out.replay_contract))
        return {};
    if (auto features = value->find("features"); features != value->end()) {
        if (!features->is_array())
            return {};
        std::set<std::string, std::less<>> seen;
        for (auto item = (*features).cbegin(); item != (*features).cend(); ++item) {
            if (!item->is_string())
                return {};
            auto feature = item->get<std::string>();
            if ((feature != "unsigned_reasoning" && feature != "private_recovery_replay" &&
                 feature != "subscription_access" && feature != "response_continuation") ||
                !seen.insert(feature).second)
                return {};
            out.features.push_back(transfer::move(feature));
        }
    }
    if (auto options = value->find("options"); options != value->end()) {
        if (!options->is_object())
            return {};
        wire_json::replace(&out.options, *options);
    }
    return out;
}
inline bool positive(ir::Json const* value) {
    if (value->is_number_unsigned())
        return value->get<std::uint64_t>() > 0;
    return value->is_number_integer() && value->get<std::int64_t>() > 0;
}
inline std::optional<ir::Json> policy_document(std::string_view encoded) {
    if (strip(std::string(encoded)) == "null")
        return ir::Json::object();
    auto split = ir::split_json_object(encoded);
    auto* members = std::get_if<ir::JsonObjectMembers>(&split);
    if (!members)
        return {};
    auto result = ir::Json::object();
    for (auto member = (*members).begin(); member != (*members).end(); ++member) {
        if (discovery(member->key))
            continue;
        auto parsed = ir::parse_json(member->value);
        auto* value = std::get_if<ir::Json>(&parsed);
        if (!value)
            return {};
        wire_json::put(&result, std::exchange(member->key, {}),
                       std::get<ir::Json>(transfer::move(parsed)));
    }
    return result;
}
}
inline std::variant<Declaration, DeclarationField> decode_declaration(Row row) {
    using namespace declarations;
    if ((row.display_name && !ir::valid_utf8(*row.display_name)) ||
        (row.notes && !ir::valid_utf8(*row.notes)))
        return DeclarationField::identity;
    if (!slug(row.provider) || !exact_nonempty(row.model_id) ||
        row.endpoint_id != row.provider + "-" + row.model_id || !exact_nonempty(row.wire_shape))
        return DeclarationField::identity;
    if (!exact_nonempty(row.base_url) || (row.transport != "http" && row.transport != "websocket"))
        return DeclarationField::transport;
    if ((row.auth_kind != "api_key_ref" && row.auth_kind != "oauth" &&
         row.auth_kind != "local_provider_auth") ||
        (row.auth_kind != "local_provider_auth" && !exact_nonempty(row.credential_ref)) ||
        (!row.credential_ref.empty() && !exact_nonempty(row.credential_ref)))
        return DeclarationField::access;
    if ((row.context_window && *row.context_window <= 0) ||
        (row.max_output_tokens && *row.max_output_tokens <= 0))
        return DeclarationField::capacity;
    auto levels = strings(row.thinking_levels_blob, true);
    auto default_level = strip(row.default_thinking_level);
    std::ranges::transform(default_level, default_level.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    if (!levels || levels->empty() || std::ranges::find(*levels, default_level) == levels->end())
        return DeclarationField::levels;
    auto inputs = strings(row.input_modalities_blob, false),
         outputs = strings(row.output_modalities_blob, false);
    if (!inputs || !outputs)
        return DeclarationField::modalities;
    auto capabilities = policy_document(row.capabilities_blob);
    if (!capabilities)
        return DeclarationField::capabilities;
    if (auto physical = capabilities->find("physical_context_window");
        physical != capabilities->end() && !physical->is_null() && !positive(&*physical))
        return DeclarationField::capacity;
    if (auto pricing = capabilities->find("allow_long_context_pricing");
        pricing != capabilities->end() && !pricing->is_boolean())
        return DeclarationField::capabilities;
    std::optional<ImageDeclaration> model;
    if (auto declared = capabilities->find("native_model");
        declared != capabilities->end() && !declared->is_null()) {
        auto resolved = image(&*declared);
        if (!resolved)
            return DeclarationField::image;
        model.emplace(*transfer::move(resolved));
    }
    if (auto aliases = capabilities->find("replay_endpoint_aliases");
        aliases != capabilities->end()) {
        if (!aliases->is_object())
            return DeclarationField::replay_aliases;
        for (auto it = aliases->begin(); it != aliases->end(); ++it)
            if (strip(it.key()).empty() || !it->is_string() || !origin(it->get<std::string>()))
                return DeclarationField::replay_aliases;
    }
    return Declaration{transfer::move(row),           *transfer::move(levels),
                       *transfer::move(inputs),       *transfer::move(outputs),
                       transfer::move(default_level), *transfer::move(capabilities),
                       transfer::move(model)};
}
inline DeclarationInventory decode_declarations(Inventory input) {
    if (!input)
        return {input.code, input.sqlite_code, std::exchange(input.diagnostic, {})};
    DeclarationInventory result;
    result.rows.reserve(input.rows.size());
    std::set<std::string, std::less<>> seen;
    for (auto row : transfer::Drain{transfer::move(input).rows}) {
        auto identity = row.endpoint_id;
        if (!seen.insert(identity).second)
            return {settings::Code::invalid, 0, "duplicate endpoint declaration",
                    DeclarationField::identity, transfer::move(identity)};
        auto decoded = decode_declaration(transfer::move(row));
        if (auto* failure = std::get_if<DeclarationField>(&decoded))
            return {settings::Code::invalid, 0, "invalid native endpoint declaration", *failure,
                    transfer::move(identity)};
        result.rows.push_back(std::get<Declaration>(transfer::move(decoded)));
    }
    return result;
}
}
