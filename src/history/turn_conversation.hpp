#pragma once
#include "visibility.hpp"

namespace pal::native_v1::history {
namespace ir = ::pal::native_v1::ir;

// Passive conversation receipts. Canonical fields are owning typed values;
// older malformed or extended records retain their original durable spelling.
using ConversationFlag = std::variant<std::monostate, bool, ir::Json>;
inline ConversationFlag import_conversation_flag(ir::Json value) {
    if (value.is_boolean())
        return value.get<bool>();
    return value;
}
inline bool conversation_flag(ConversationFlag const& flag) noexcept {
    if (auto* value = std::get_if<bool>(&flag))
        return *value;
    if (auto* raw = std::get_if<ir::Json>(&flag))
        return visibility::truthy(*raw);
    return false;
}
inline void export_conversation_flag(ir::Json& fields, char const* key,
                                     ConversationFlag const& flag) {
    if (auto* value = std::get_if<bool>(&flag))
        fields[key] = *value;
    else if (auto* raw = std::get_if<ir::Json>(&flag))
        fields[key] = *raw;
}
inline ir::Json conversation_value(ir::ConversationAnnotation const& annotation,
                                   ir::Json fallback = nullptr) {
    if (auto* value = std::get_if<std::string>(&annotation))
        return *value;
    if (auto* raw = std::get_if<ir::Json>(&annotation))
        return *raw;
    return fallback;
}
struct ConversationReply {
    std::string id, source, text;
    ir::ConversationAnnotation timestamp;
    ConversationFlag partial;
    ir::Json extensions = ir::Json::object();
};
using ConversationReplyRow = std::variant<ConversationReply, ir::Json>;
using ConversationReplies = std::vector<ConversationReplyRow>;
using ConversationReplyLedger = std::variant<std::monostate, ConversationReplies, ir::Json>;
inline ConversationReplyRow import_conversation_reply(ir::Json row) {
    if (!row.is_object())
        return row;
    auto id = row.find("message_id"), source = row.find("source_message_id"),
         text = row.find("text");
    if (id == row.end() || !id->is_string() || source == row.end() || !source->is_string() ||
        text == row.end() || !text->is_string())
        return row;
    ConversationReply result{std::move(id->get_ref<std::string&>()),
                             std::move(source->get_ref<std::string&>()),
                             std::move(text->get_ref<std::string&>())};
    row.erase("message_id");
    row.erase("source_message_id");
    row.erase("text");
    if (auto found = row.find("timestamp"); found != row.end()) {
        result.timestamp = ir::conversation_annotation(std::move(*found));
        row.erase(found);
    }
    if (auto found = row.find("partial"); found != row.end()) {
        result.partial = import_conversation_flag(std::move(*found));
        row.erase(found);
    }
    result.extensions = std::move(row);
    return result;
}
inline ir::Json export_conversation_reply(ConversationReplyRow const& row) {
    if (auto* legacy = std::get_if<ir::Json>(&row))
        return *legacy;
    auto const& value = std::get<ConversationReply>(row);
    auto result = value.extensions;
    result["message_id"] = value.id;
    result["source_message_id"] = value.source;
    result["text"] = value.text;
    ir::export_conversation_annotation(result, "timestamp", value.timestamp);
    export_conversation_flag(result, "partial", value.partial);
    return result;
}
struct TurnConversationRecord {
    ConversationFlag tracking;
    ir::ConversationAnnotation input_kind;
    ConversationReplyLedger replies;

    [[nodiscard]] bool tracked() const noexcept {
        return conversation_flag(tracking);
    }
    // Import at the record boundary only. Retained revisions move/copy the
    // already detached owner and never reparse the archived reply list.
    [[nodiscard]] bool import(ir::Json& fields) {
        if (!fields.is_object())
            return false;
        if (auto found = fields.find("conversation_tracking"); found != fields.end()) {
            if (tracking.index() != 0)
                return false;
            tracking = import_conversation_flag(std::move(*found));
            fields.erase(found);
        }
        if (auto found = fields.find("conversation_input_kind"); found != fields.end()) {
            if (input_kind.index() != 0)
                return false;
            input_kind = ir::conversation_annotation(std::move(*found));
            fields.erase(found);
        }
        if (auto found = fields.find("conversation_replies"); found != fields.end()) {
            if (replies.index() != 0)
                return false;
            if (found->is_array()) {
                ConversationReplies values;
                values.reserve(found->size());
                for (auto& row : *found)
                    values.push_back(import_conversation_reply(std::move(row)));
                replies = std::move(values);
            } else
                replies = std::move(*found);
            fields.erase(found);
        }
        return true;
    }
    [[nodiscard]] ir::Json export_fields(ir::Json fields) const {
        export_conversation_flag(fields, "conversation_tracking", tracking);
        ir::export_conversation_annotation(fields, "conversation_input_kind", input_kind);
        if (auto* legacy = std::get_if<ir::Json>(&replies))
            fields["conversation_replies"] = *legacy;
        else if (auto* rows = std::get_if<ConversationReplies>(&replies)) {
            auto output = ir::Json::array();
            output.get_ref<ir::Json::array_t&>().reserve(rows->size());
            for (auto const& row : *rows)
                output.push_back(export_conversation_reply(row));
            fields["conversation_replies"] = std::move(output);
        }
        return fields;
    }
};
}
