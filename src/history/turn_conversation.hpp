#pragma once
#include "../include/pal_native/variant_access.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
inline bool conversation_flag(ConversationFlag const* flag) noexcept {
    if (auto* value = std::get_if<bool>(flag))
        return *value;
    if (auto* raw = std::get_if<ir::Json>(flag))
        return visibility::truthy(&*raw);
    return false;
}
inline void export_conversation_flag(ir::Json* fields, char const* key,
                                     ConversationFlag const* flag) {
    if (auto* value = std::get_if<bool>(flag))
        wire_json::put(fields, key, *value);
    else if (auto* raw = std::get_if<ir::Json>(flag))
        wire_json::put(fields, key, *raw);
}
inline ir::Json conversation_value(ir::ConversationAnnotation const* annotation,
                                   ir::Json fallback) {
    if (auto* value = std::get_if<std::string>(annotation))
        return *value;
    if (auto* raw = std::get_if<ir::Json>(annotation))
        return *raw;
    return fallback;
}
inline ir::Json conversation_value(ir::ConversationAnnotation const* annotation) {
    return conversation_value(annotation, nullptr);
}

struct ConversationReply {
    std::string id, source, text;
    ir::ConversationAnnotation timestamp{};
    ConversationFlag partial{};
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
    ConversationReply result{std::exchange(id->get_ref<std::string&>(), {}),
                             std::exchange(source->get_ref<std::string&>(), {}),
                             std::exchange(text->get_ref<std::string&>(), {})};
    row.erase("message_id");
    row.erase("source_message_id");
    row.erase("text");
    if (auto found = row.find("timestamp"); found != row.end()) {
        transfer::install(&result.timestamp,
                          ir::conversation_annotation(std::exchange(*found, {})));
        row.erase(found);
    }
    if (auto found = row.find("partial"); found != row.end()) {
        transfer::install(&result.partial, import_conversation_flag(std::exchange(*found, {})));
        row.erase(found);
    }
    wire_json::replace(&result.extensions, transfer::move(row));
    return result;
}
inline ir::Json export_conversation_reply(ConversationReplyRow const* row) {
    if (auto* legacy = std::get_if<ir::Json>(row))
        return *legacy;
    auto const* value = &std::get<ConversationReply>(*row);
    auto result = value->extensions;
    wire_json::put(&result, "message_id", value->id);
    wire_json::put(&result, "source_message_id", value->source);
    wire_json::put(&result, "text", value->text);
    ir::export_conversation_annotation(&result, "timestamp", &value->timestamp);
    export_conversation_flag(&result, "partial", &value->partial);
    return result;
}
struct TurnConversationRecord {
    ConversationFlag tracking;
    ir::ConversationAnnotation input_kind;
    ConversationReplyLedger replies;

    [[nodiscard]] bool tracked() const noexcept {
        return conversation_flag(&tracking);
    }
    // Import at the record boundary only. Retained revisions move/copy the
    // already detached owner and never reparse the archived reply list.
    [[nodiscard]] bool import(ir::Json* fields) {
        if (!fields->is_object())
            return false;
        if (auto found = fields->find("conversation_tracking"); found != fields->end()) {
            if (tracking.index() != 0)
                return false;
            transfer::install(&tracking, import_conversation_flag(std::exchange(*found, {})));
            fields->erase(found);
        }
        if (auto found = fields->find("conversation_input_kind"); found != fields->end()) {
            if (input_kind.index() != 0)
                return false;
            transfer::install(&input_kind, ir::conversation_annotation(std::exchange(*found, {})));
            fields->erase(found);
        }
        if (auto found = fields->find("conversation_replies"); found != fields->end()) {
            if (replies.index() != 0)
                return false;
            if (found->is_array()) {
                ConversationReplies values;
                values.reserve(found->size());
                for (auto row = (*found).begin(); row != (*found).end(); ++row)
                    values.push_back(import_conversation_reply(std::exchange(*row, {})));
                replies.emplace<ConversationReplies>(transfer::move(values));
            } else
                replies.emplace<ir::Json>(std::exchange(*found, {}));
            fields->erase(found);
        }
        return true;
    }
    [[nodiscard]] ir::Json export_fields(ir::Json fields) const {
        export_conversation_flag(&fields, "conversation_tracking", &tracking);
        ir::export_conversation_annotation(&fields, "conversation_input_kind", &input_kind);
        if (auto* legacy = std::get_if<ir::Json>(&replies))
            wire_json::put(&fields, "conversation_replies", *legacy);
        else if (auto* rows = std::get_if<ConversationReplies>(&replies)) {
            auto output = ir::Json::array();
            output.get_ref<ir::Json::array_t&>().reserve(rows->size());
            for (auto row = (*rows).cbegin(); row != (*rows).cend(); ++row)
                output.push_back(export_conversation_reply(&*row));
            wire_json::put(&fields, "conversation_replies", transfer::move(output));
        }
        return fields;
    }
};
}
