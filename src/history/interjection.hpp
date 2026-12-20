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
    } else if (auto* typed = std::get_if<IngressParts>(&input)) {
        if (typed->id.find_first_not_of(" \t\r\n\v\f") == typed->id.npos ||
            typed->id.find('\0') != typed->id.npos || !ir::valid_utf8(typed->id) ||
            human_body_code(typed->body) == HumanBodyCode::invalid)
            return ir::Error{ir::ErrorKind::schema, "invalid native human body"};
        message.message_id = std::move(typed->id);
        message.semantic_kind = "user_request";
        message.parts.reserve(typed->body.parts.size());
        for (auto& part : typed->body.parts)
            std::visit(
                [&](auto& value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, HumanText>)
                        message.parts.emplace_back(ir::Text{std::move(value.text)});
                    else if constexpr (std::is_same_v<T, HumanInlineImage>)
                        message.parts.emplace_back(
                            ir::Image{std::move(value.data_uri), std::move(value.media_type)});
                    else
                        message.parts.emplace_back(ir::ArtifactRef{
                            std::move(value.artifact_id), std::move(value.kind),
                            std::move(value.file_name), std::move(value.summary),
                            std::move(value.status), std::move(value.available_actions)});
                },
                part);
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
    if (auto error = ir::import_conversation_record(message))
        return *error;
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
        message.owner.conversation.origin = std::string("user");
        message.owner.conversation.timestamp = std::move(member.created_at);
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
    std::vector<ir::InterjectionProvenance> sources;
    sources.reserve(members.size());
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
        ir::InterjectionProvenance source;
        source.message_id = std::move(current.message_id);
        // A merged source is a durable provenance record, not model input.
        // Preserve the individual source's typed annotations in its old format.
        auto local = std::move(current.metadata);
        ir::export_conversation_record(local, current.owner.conversation);
        source.source_metadata = std::move(local);
        std::string text;
        for (auto& part : current.parts) {
            if (track_sources)
                if (auto* value = std::get_if<ir::Text>(&part))
                    text += value->text;
            merged.parts.emplace_back(std::move(part));
        }
        if (track_sources)
            source.conversation_text = std::move(text);
        sources.push_back(std::move(source));
    }
    identities += ']';
    auto digest = prompt_context::digest(identities);
    if (auto* error = std::get_if<prompt_context::Failure>(&digest))
        return ir::Error{ir::ErrorKind::schema, error->diagnostic};
    merged.message_id = "interjection-batch:" + std::get<std::string>(digest);
    merged.owner.conversation.sources = std::move(sources);
    return merged;
}
}
