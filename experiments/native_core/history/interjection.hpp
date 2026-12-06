#pragma once
#include <concepts>
#include "pal_native/ingress.hpp"
#include "prompt_context.hpp"
#include "pal_native/json_values.hpp"

namespace pal::native_v1::history {
using InterjectionSource = std::variant<InterjectionMember, RegisteredBody>;
struct InterjectionAppend {
    std::vector<InterjectionSource> members;
    bool track_sources;
    std::string timestamp;
    std::optional<std::string> opening_turn{};
};

template <class Input>
    requires std::same_as<std::remove_cvref_t<Input>, IngressMessage>
inline ir::Result<ir::Message> read_ingress_message(Input&& input) {
    if (std::holds_alternative<InvalidIngress>(input))
        return ir::Error{ir::ErrorKind::schema, "invalid interjection member"};
    ir::Message message;
    if (auto* text = std::get_if<IngressText>(&input)) {
        if (text->id.find_first_not_of(" \t\r\n\v\f") == std::string::npos ||
            !ir::valid_utf8(text->id) || !ir::valid_utf8(text->text) ||
            !ir::valid_utf8(text->semantic_kind))
            return ir::Error{ir::ErrorKind::schema, "invalid user text or identity"};
        message.semantic_kind = std::move(text->semantic_kind);
        message.message_id = std::move(text->id);
        message.parts.emplace_back(ir::Text{std::move(text->text)});
        if (text->metadata != "{}") {
            auto parsed = ir::parse_json(text->metadata);
            if (auto* error = std::get_if<ir::Error>(&parsed))
                return *error;
            message.metadata = std::get<ir::Json>(std::move(parsed));
            if (!message.metadata.is_object())
                return ir::Error{ir::ErrorKind::schema, "invalid user metadata"};
        }
    } else {
        auto parsed = ir::parse_json(std::get<std::string>(input));
        if (auto* error = std::get_if<ir::Error>(&parsed))
            return *error;
        auto decoded = ir::decode_message(std::get<ir::Json>(std::move(parsed)));
        if (auto* error = std::get_if<ir::Error>(&decoded))
            return *error;
        message = std::get<ir::Message>(std::move(decoded));
        if (message.role != ir::Role::user)
            return ir::Error{ir::ErrorKind::schema, "initial message requires user role"};
    }
    return message;
}
template <class Member>
    requires std::same_as<std::remove_cvref_t<Member>, InterjectionMember>
inline ir::Result<ir::Message> read_interjection_member(Member&& member, bool track_sources) {
    auto value = read_ingress_message(std::move(member.input));
    if (auto* error = std::get_if<ir::Error>(&value))
        return *error;
    auto message = std::get<ir::Message>(std::move(value));
    if (message.parts.empty())
        return ir::Error{ir::ErrorKind::schema, "empty interjection member"};
    message.semantic_kind = "user_interjection";
    if (track_sources) {
        if (!ir::valid_utf8(member.created_at))
            return ir::Error{ir::ErrorKind::schema, "invalid interjection timestamp"};
        message.metadata["conversation_origin"] = "user";
        message.metadata["conversation_timestamp"] = std::move(member.created_at);
    }
    return message;
}

inline ir::Result<ir::Message> read_interjection_source(InterjectionSource source, bool tracking) {
    if (auto* input = std::get_if<InterjectionMember>(&source))
        return read_interjection_member(std::move(*input), tracking);
    auto const& registered = std::get<RegisteredBody>(source);
    if (!registered)
        return ir::Error{ir::ErrorKind::schema, "missing registered interjection"};
    return read_interjection_member(registered->message, tracking);
}

inline ir::Result<ir::Message> merge_interjection(std::vector<InterjectionSource> members,
                                                  bool track_sources) {
    if (members.empty())
        return ir::Error{ir::ErrorKind::schema, "empty interjection"};
    if (members.size() == 1)
        return read_interjection_source(std::move(members.front()), track_sources);
    ir::Message merged;
    merged.semantic_kind = "user_interjection";
    merged.parts.reserve(members.size());
    auto sources = ir::Json::array();
    sources.get_ref<ir::Json::array_t&>().reserve(members.size());
    // Existing journals identify a batch by SHA256 of Python json.dumps(ids).
    std::string identities{"["};
    for (auto& member : members) {
        auto decoded = read_interjection_source(std::move(member), track_sources);
        if (auto* error = std::get_if<ir::Error>(&decoded))
            return *error;
        auto current = std::get<ir::Message>(std::move(decoded));
        if (!merged.parts.empty()) {
            identities += ", ";
            merged.parts.emplace_back(ir::Text{"\n\n"});
        }
        identities += ir::Json(current.message_id).dump(-1, ' ', true);
        ir::Json source = ir::Json::object();
        source["message_id"] = std::move(current.message_id);
        source["metadata"] = std::move(current.metadata);
        std::string text;
        for (auto& part : current.parts) {
            if (track_sources)
                if (auto* value = std::get_if<ir::Text>(&part))
                    text += value->text;
            merged.parts.emplace_back(std::move(part));
        }
        if (track_sources)
            source["conversation_text"] = std::move(text);
        sources.push_back(std::move(source));
    }
    identities += ']';
    auto digest = prompt_context::digest(identities);
    if (auto* error = std::get_if<prompt_context::Failure>(&digest))
        return ir::Error{ir::ErrorKind::schema, error->diagnostic};
    merged.message_id = "interjection-batch:" + std::get<std::string>(digest);
    merged.metadata["interjection_sources"] = std::move(sources);
    return merged;
}
}
