#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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

inline ir::Result<ir::Message> read_ingress_message(IngressMessage input) {
    if (std::holds_alternative<InvalidIngress>(input))
        return ir::Error{ir::ErrorKind::schema, "invalid interjection member"};
    ir::Message message;
    if (auto* text = std::get_if<IngressText>(&input)) {
        if (text->id.find_first_not_of(" \t\r\n\v\f") == std::string::npos ||
            !ir::valid_utf8(text->id) || !ir::valid_utf8(text->text) ||
            !ir::valid_utf8(text->semantic_kind))
            return ir::Error{ir::ErrorKind::schema, "invalid user text or identity"};
        message.semantic_kind.assign(std::exchange(text->semantic_kind, {}));
        message.message_id.assign(std::exchange(text->id, {}));
        message.parts.emplace_back(ir::Text{std::exchange(text->text, {})});
        if (text->metadata != "{}") {
            auto parsed = ir::parse_json(text->metadata);
            if (std::holds_alternative<ir::Error>(parsed))
                return std::get<ir::Error>(transfer::move(parsed));
            wire_json::replace(&message.metadata, std::get<ir::Json>(transfer::move(parsed)));
            if (!message.metadata.is_object())
                return ir::Error{ir::ErrorKind::schema, "invalid user metadata"};
        }
    } else if (auto* typed = std::get_if<IngressParts>(&input)) {
        if (typed->id.find_first_not_of(" \t\r\n\v\f") == typed->id.npos ||
            typed->id.find('\0') != typed->id.npos || !ir::valid_utf8(typed->id) ||
            typed->body.code() == HumanBodyCode::invalid)
            return ir::Error{ir::ErrorKind::schema, "invalid native human body"};
        message.message_id.assign(std::exchange(typed->id, {}));
        message.semantic_kind.assign("user_request");
        message.parts.reserve(typed->body.parts.size());
        for (auto part : transfer::Drain{std::exchange(typed->body.parts, {})})
            std::visit(
                [parts = &message.parts](auto value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, HumanText>)
                        parts->emplace_back(ir::Text{std::exchange(value.text, {})});
                    else if constexpr (std::is_same_v<T, HumanInlineImage>)
                        parts->emplace_back(ir::Image{std::exchange(value.data_uri, {}),
                                                      std::exchange(value.media_type, {})});
                    else
                        parts->emplace_back(ir::ArtifactRef{
                            std::exchange(value.artifact_id, {}), std::exchange(value.kind, {}),
                            std::exchange(value.file_name, {}), std::exchange(value.summary, {}),
                            std::exchange(value.status, {}),
                            std::exchange(value.available_actions, {})});
                },
                transfer::move(part));
    } else {
        auto parsed = ir::parse_json(std::get<std::string>(input));
        if (std::holds_alternative<ir::Error>(parsed))
            return std::get<ir::Error>(transfer::move(parsed));
        auto decoded = ir::decode_message(std::get<ir::Json>(transfer::move(parsed)));
        if (std::holds_alternative<ir::Error>(decoded))
            return std::get<ir::Error>(transfer::move(decoded));
        auto original = std::get<ir::Message>(transfer::move(decoded));
        if (original.role != ir::Role::user)
            return ir::Error{ir::ErrorKind::schema, "initial message requires user role"};
        if (auto error = original.import_conversation_record())
            return *error;
        return original;
    }
    if (auto error = message.import_conversation_record())
        return *error;
    return message;
}
inline ir::Result<ir::Message> read_interjection_member(InterjectionMember member,
                                                        bool track_sources) {
    auto value = read_ingress_message(std::exchange(member.input, {}));
    if (std::holds_alternative<ir::Error>(value))
        return std::get<ir::Error>(transfer::move(value));
    auto message = std::get<ir::Message>(transfer::move(value));
    if (message.parts.empty())
        return ir::Error{ir::ErrorKind::schema, "empty interjection member"};
    message.semantic_kind.assign("user_interjection");
    if (track_sources) {
        if (!ir::valid_utf8(member.created_at))
            return ir::Error{ir::ErrorKind::schema, "invalid interjection timestamp"};
        message.owner.conversation.origin.emplace<std::string>("user");
        message.owner.conversation.timestamp.emplace<std::string>(
            transfer::move(member).created_at);
    }
    return message;
}

inline ir::Result<ir::Message> read_interjection_source(InterjectionSource source, bool tracking) {
    if (std::holds_alternative<InterjectionMember>(source))
        return read_interjection_member(std::get<InterjectionMember>(transfer::move(source)),
                                        tracking);
    auto const* registered = &std::get<RegisteredBody>(source);
    if (!*registered)
        return ir::Error{ir::ErrorKind::schema, "missing registered interjection"};
    return read_interjection_member((*registered)->message, tracking);
}

inline ir::Result<ir::Message> merge_interjection(std::vector<InterjectionSource> members,
                                                  bool track_sources) {
    if (members.empty())
        return ir::Error{ir::ErrorKind::schema, "empty interjection"};
    if (members.size() == 1)
        return read_interjection_source(std::exchange(members.front(), {}), track_sources);
    ir::Message merged;
    merged.semantic_kind.assign("user_interjection");
    merged.parts.reserve(members.size());
    std::vector<ir::InterjectionProvenance> sources;
    sources.reserve(members.size());
    // Existing journals identify a batch by SHA256 of Python json.dumps(ids).
    std::string identities{"["};
    for (auto member : transfer::Drain{transfer::move(members)}) {
        auto decoded = read_interjection_source(transfer::move(member), track_sources);
        if (std::holds_alternative<ir::Error>(decoded))
            return std::get<ir::Error>(transfer::move(decoded));
        auto current = std::get<ir::Message>(transfer::move(decoded));
        if (!merged.parts.empty()) {
            identities += ", ";
            merged.parts.emplace_back(ir::Text{"\n\n"});
        }
        identities += ir::Json(current.message_id).dump(-1, ' ', true);
        ir::InterjectionProvenance source;
        source.message_id.assign(std::exchange(current.message_id, {}));
        // A merged source is a durable provenance record, not model input.
        // Preserve the individual source's typed annotations in its old format.
        auto local = std::exchange(current.metadata, {});
        ir::export_conversation_record(&local, &current.owner.conversation);
        wire_json::replace(&source.source_metadata, transfer::move(local));
        std::string text;
        for (auto part : transfer::Drain{transfer::move(current).parts}) {
            if (track_sources)
                if (auto* value = std::get_if<ir::Text>(&part))
                    text += value->text;
            merged.parts.emplace_back(transfer::move(part));
        }
        if (track_sources)
            source.conversation_text.emplace(transfer::move(text));
        sources.push_back(transfer::move(source));
    }
    identities += ']';
    auto digest = prompt_context::digest(identities);
    if (std::holds_alternative<prompt_context::Failure>(digest))
        return ir::Error{ir::ErrorKind::schema,
                         std::get<prompt_context::Failure>(transfer::move(digest)).diagnostic};
    merged.message_id.assign("interjection-batch:" + std::get<std::string>(digest));
    merged.owner.conversation.sources.emplace<decltype(sources)>(transfer::move(sources));
    return merged;
}
}
