#pragma once
#include "../include/pal_native/variant_access.hpp"
#include "message_series.hpp"
#include "turn_conversation.hpp"
#include <cmath>
#include <compare>
#include <set>
#include "../include/pal_native/thread_affinity.hpp"

namespace pal::native_v1::history {
struct SubmissionPosition {
    void advance(std::uint64_t turns, std::uint64_t messages) noexcept {
        whole = turns;
        intra = messages;
    }
    std::uint64_t whole = 0, intra = 0;
    friend auto operator<=>(SubmissionPosition, SubmissionPosition) = default;
};
struct SubmissionFence {
    std::string incarnation, cut_id;
    std::uint64_t revision = 0;
    SubmissionPosition position;
    friend bool operator==(SubmissionFence, SubmissionFence) = default;
};
struct SubmissionIds {
    std::set<std::string, std::less<>> values;
};
// A detached slice of a sealed base plus, only if selected, the live draft.
// No mutable Record or lease borrow escapes the owner's read operation.
struct SubmissionSpan {
    MessageSeries base;
    std::size_t begin = 0, end = 0;
    std::optional<ir::Message> draft;
    [[nodiscard]] std::size_t size() const noexcept {
        return end - begin + bool(draft);
    }
    [[nodiscard]] ir::Message const* at(std::size_t index) const noexcept {
        return index < end - begin ? (*base)[begin + index] : &*draft;
    }
};
// Diagnostic evidence is an immutable physical R snapshot, not a
// submission/compaction authority. No record or table borrow escapes.
struct DiagnosticRight {
    std::vector<SubmissionSpan> spans;
    std::size_t count = 0;
};
struct DiagnosticRightPin {
    flux_foundry::lite_ptr<DiagnosticRight const> value;
};
struct SubmissionProof {
    std::uint64_t table = 0;
    SubmissionFence fence;
    SubmissionPosition target;
    std::size_t count = 0;
    SubmissionIds required;
    std::vector<SubmissionSpan> spans;
};
struct SubmissionPin {
    flux_foundry::lite_ptr<SubmissionProof const> value;
    std::optional<ThreadAffinity> owner{};
};
// A compact proof owns exact immutable L spans, not a record/table borrow.
enum class TurnState { active, settled, interrupted, aborted };
struct FrozenTurnHeader {
    TurnState state;
    std::uint64_t revision;
    ir::Json metadata;
    std::uint64_t borrowed_token{};
    TurnConversationRecord conversation{};
};
struct FrozenTurnSpan {
    std::string turn_id;
    SubmissionSpan messages;
    std::optional<FrozenTurnHeader> header;
};
struct FrozenSpanProof {
    struct MessagePosition {
        std::size_t turn, message;
    };
    std::uint64_t table = 0;
    SubmissionPosition cut;
    std::vector<FrozenTurnSpan> turns;
    std::optional<std::vector<MessagePosition>> compact_reference_messages{};
};
struct FrozenSpanPin {
    flux_foundry::lite_ptr<FrozenSpanProof const> value;
    std::optional<ThreadAffinity> owner{};
    std::string stamp;
};

// Canonical IR equality without JSON serialization. JSON mappings are
// order-independent and numbers follow Python's exact numeric equality
// (including bool), not lossy promotion of a 64-bit integer to double.
namespace submission_detail {
inline bool numeric(ir::Json const* v) noexcept {
    return v->is_number() || v->is_boolean();
}
inline bool unsigned_like(ir::Json const* v) noexcept {
    return v->is_number_unsigned() || v->is_boolean();
}
inline std::uint64_t unsigned_value(ir::Json const* v) noexcept {
    return v->is_boolean() ? std::uint64_t(v->get<bool>()) : v->get<std::uint64_t>();
}
inline bool numeric_equal(ir::Json const* a, ir::Json const* b) noexcept {
    if (a->is_number_float()) {
        auto d = a->get<double>();
        if (b->is_number_float())
            return d == b->get<double>();
        if (!std::isfinite(d) || std::trunc(d) != d)
            return false;
        if (unsigned_like(b))
            return d >= 0 && d < 18446744073709551616.0 &&
                   static_cast<std::uint64_t>(d) == unsigned_value(b);
        return d >= -9223372036854775808.0 && d < 9223372036854775808.0 &&
               static_cast<std::int64_t>(d) == b->get<std::int64_t>();
    }
    if (b->is_number_float())
        return numeric_equal(b, a);
    if (unsigned_like(a)) {
        if (unsigned_like(b))
            return unsigned_value(a) == unsigned_value(b);
        auto n = b->get<std::int64_t>();
        return n >= 0 && unsigned_value(a) == static_cast<std::uint64_t>(n);
    }
    if (unsigned_like(b))
        return numeric_equal(b, a);
    return a->get<std::int64_t>() == b->get<std::int64_t>();
}
inline bool json_equal(ir::Json const* a, ir::Json const* b) noexcept {
    if (numeric(a) && numeric(b))
        return numeric_equal(a, b);
    if (a->type() != b->type())
        return false;
    if (a->is_object()) {
        if (a->size() != b->size())
            return false;
        for (auto it = a->begin(); it != a->end(); ++it) {
            auto found = b->find(it.key());
            if (found == b->end() || !json_equal(&it.value(), &*found))
                return false;
        }
        return true;
    }
    if (a->is_array()) {
        if (a->size() != b->size())
            return false;
        for (std::size_t i = 0; i < a->size(); ++i)
            if (!json_equal(&(*a)[i], &(*b)[i]))
                return false;
        return true;
    }
    return *a == *b;
}
// A frozen compact fence is representation-sensitive: preserve ordered open
// replay/metadata objects and distinguish integral, floating and boolean
// representations. Equal signed/unsigned integers serialize identically.
inline bool frozen_json_equal(ir::Json const* a, ir::Json const* b) noexcept {
    if (a->is_number_integer() && b->is_number_integer())
        return numeric_equal(a, b);
    if (a->type() != b->type())
        return false;
    if (a->is_number_float())
        return a->get<double>() == b->get<double>() &&
               std::signbit(a->get<double>()) == std::signbit(b->get<double>());
    if (a->is_object()) {
        if (a->size() != b->size())
            return false;
        auto right = b->begin();
        for (auto left = a->begin(); left != a->end(); ++left, ++right)
            if (left.key() != right.key() || !frozen_json_equal(&left.value(), &right.value()))
                return false;
        return true;
    }
    if (a->is_array()) {
        if (a->size() != b->size())
            return false;
        for (std::size_t i = 0; i < a->size(); ++i)
            if (!frozen_json_equal(&(*a)[i], &(*b)[i]))
                return false;
        return true;
    }
    return *a == *b;
}
template <class Range, class Equal>
bool sequence_equal(Range const* left, Range const* right, Equal equal) noexcept {
    if (left->size() != right->size())
        return false;
    for (std::size_t i = 0; i < left->size(); ++i)
        if (!equal(&(*left)[i], &(*right)[i]))
            return false;
    return true;
}
template <class T, class Equal>
bool optional_equal(std::optional<T> const* a, std::optional<T> const* b, Equal equal) noexcept {
    return bool(*a) == bool(*b) && (!*a || equal(&**a, &**b));
}
inline bool snapshot_equal(ir::SnapshotRef const* a, ir::SnapshotRef const* b) noexcept {
    return a->snapshot_id == b->snapshot_id && a->path == b->path && a->digest == b->digest &&
           a->size_bytes == b->size_bytes && a->origin_call_id == b->origin_call_id &&
           a->coverage == b->coverage;
}
template <class Equal>
inline bool replay_equal_with(ir::Replay const* a, ir::Replay const* b, Equal equal) noexcept {
    return a->shape.value == b->shape.value && a->endpoint_id == b->endpoint_id &&
           a->model_id == b->model_id && equal(&a->payload, &b->payload) &&
           optional_equal(&a->source_payload, &b->source_payload, equal);
}
template <class Equal>
inline bool part_equal_with(ir::Part const* a, ir::Part const* b, Equal equal) noexcept {
    return transfer::inspect(a, [b, equal](auto const* x) {
        using T = std::remove_cvref_t<decltype(*x)>;
        auto* y = std::get_if<T>(b);
        if (!y)
            return false;
        if constexpr (std::is_same_v<T, ir::Text>)
            return x->text == y->text;
        else if constexpr (std::is_same_v<T, ir::Image>)
            return x->source == y->source && x->media_type == y->media_type;
        else if constexpr (std::is_same_v<T, ir::ArtifactRef>)
            return x->artifact_id == y->artifact_id && x->kind == y->kind &&
                   x->file_name == y->file_name && x->summary == y->summary &&
                   x->status == y->status && x->available_actions == y->available_actions;
        else if constexpr (std::is_same_v<T, ir::Reasoning>)
            return x->text == y->text && x->redacted == y->redacted;
        else if constexpr (std::is_same_v<T, ir::ToolCall>)
            return x->call_id == y->call_id && x->name == y->name &&
                   equal(&x->arguments, &y->arguments);
        else {
            static_assert(std::is_same_v<T, ir::ToolResult>);
            return x->call_id == y->call_id && x->name == y->name && x->content == y->content &&
                   x->ok == y->ok && x->status == y->status &&
                   optional_equal(&x->structured, &y->structured, equal) &&
                   optional_equal(&x->context_delivery, &y->context_delivery, equal) &&
                   x->replay_result_ref == y->replay_result_ref && x->effect == y->effect &&
                   x->snapshot_refs.size() == y->snapshot_refs.size() &&
                   sequence_equal(&x->snapshot_refs, &y->snapshot_refs, snapshot_equal);
        }
    });
}
template <class Equal>
inline bool conversation_equal(ir::ConversationAnnotation const* a,
                               ir::ConversationAnnotation const* b, Equal equal) noexcept {
    if (a->index() != b->index())
        return false;
    if (auto* value = std::get_if<std::string>(a))
        return *value == std::get<std::string>(*b);
    if (auto* value = std::get_if<ir::Json>(a))
        return equal(value, &std::get<ir::Json>(*b));
    return true;
}
template <class Equal>
inline bool conversation_flag_equal(ConversationFlag const* a, ConversationFlag const* b,
                                    Equal equal) noexcept {
    if (a->index() != b->index())
        return false;
    if (auto* flag = std::get_if<bool>(a))
        return *flag == std::get<bool>(*b);
    if (auto* raw = std::get_if<ir::Json>(a))
        return equal(raw, &std::get<ir::Json>(*b));
    return true;
}
template <class Equal>
inline bool conversation_reply_equal(ConversationReplyRow const* a, ConversationReplyRow const* b,
                                     Equal equal) noexcept {
    if (a->index() != b->index())
        return false;
    if (auto* raw = std::get_if<ir::Json>(a))
        return equal(raw, &std::get<ir::Json>(*b));
    auto const* x = &std::get<ConversationReply>(*a);
    auto const* y = &std::get<ConversationReply>(*b);
    return x->id == y->id && x->source == y->source && x->text == y->text &&
           conversation_equal(&x->timestamp, &y->timestamp, equal) &&
           conversation_flag_equal(&x->partial, &y->partial, equal) &&
           equal(&x->extensions, &y->extensions);
}
template <class Equal>
inline bool turn_conversation_equal(TurnConversationRecord const* a,
                                    TurnConversationRecord const* b, Equal equal) noexcept {
    if (!conversation_flag_equal(&a->tracking, &b->tracking, equal) ||
        !conversation_equal(&a->input_kind, &b->input_kind, equal) ||
        a->replies.index() != b->replies.index())
        return false;
    if (auto* raw = std::get_if<ir::Json>(&a->replies))
        return equal(raw, &std::get<ir::Json>(b->replies));
    if (auto* rows = std::get_if<ConversationReplies>(&a->replies))
        return sequence_equal(rows, &std::get<ConversationReplies>(b->replies),
                              [equal](auto const* x, auto const* y) {
                                  return conversation_reply_equal(x, y, equal);
                              });
    return true;
}
template <class Equal>
inline bool interjection_sources_equal(ir::InterjectionSources const* a,
                                       ir::InterjectionSources const* b, Equal equal) noexcept {
    if (a->index() != b->index())
        return false;
    if (auto* legacy = std::get_if<ir::Json>(a))
        return equal(legacy, &std::get<ir::Json>(*b));
    if (auto* sources = std::get_if<std::vector<ir::InterjectionProvenance>>(a)) {
        auto const* other = &std::get<std::vector<ir::InterjectionProvenance>>(*b);
        return sequence_equal(sources, other, [equal](auto const* x, auto const* y) {
            return x->message_id == y->message_id && x->conversation_text == y->conversation_text &&
                   equal(&x->source_metadata, &y->source_metadata);
        });
    }
    return true;
}
template <class Equal>
inline bool summary_archive_equal(ir::SummaryArchiveReference const* a,
                                  ir::SummaryArchiveReference const* b, Equal equal) noexcept {
    if (a->index() != b->index())
        return false;
    if (auto* legacy = std::get_if<ir::Json>(a))
        return equal(legacy, &std::get<ir::Json>(*b));
    if (auto* record = std::get_if<ir::SummaryArchiveRecord>(a)) {
        auto const* other = &std::get<ir::SummaryArchiveRecord>(*b);
        return conversation_equal(&record->compact_op_id, &other->compact_op_id, equal) &&
               equal(&record->fields, &other->fields);
    }
    return true;
}
template <class Equal>
inline bool context_value_equal(ir::ContextValue const* a, ir::ContextValue const* b,
                                Equal equal) noexcept {
    if (a->index() != b->index())
        return false;
    return transfer::inspect(a, [b, equal](auto const* x) {
        using T = std::remove_cvref_t<decltype(*x)>;
        auto const* y = &std::get<T>(*b);
        if constexpr (std::is_same_v<T, ir::Json>)
            return equal(x, y);
        else
            return *x == *y;
    });
}
template <class Equal>
inline bool context_record_equal(ir::MessageOwnerRecord const* a, ir::MessageOwnerRecord const* b,
                                 Equal equal) noexcept {
    return sequence_equal(&a->context.fields, &b->context.fields,
                          [equal](auto const* x, auto const* y) {
                              return x->field == y->field &&
                                     context_value_equal(&x->value, &y->value, equal);
                          }) &&
           optional_equal(&a->context_projection, &b->context_projection,
                          [](auto const* x, auto const* y) {
                              return x->author == y->author && x->scope_empty == y->scope_empty &&
                                     x->tool_context == y->tool_context && x->invalid == y->invalid;
                          });
}
template <class Equal>
inline bool commitments_equal(ir::ProviderCommitRecord const* a, ir::ProviderCommitRecord const* b,
                              Equal equal) noexcept {
    if (a->index() != b->index())
        return false;
    if (auto* legacy = std::get_if<ir::Json>(a))
        return equal(legacy, &std::get<ir::Json>(*b));
    if (auto* receipts = std::get_if<ir::ProviderItemReceipts>(a))
        return sequence_equal(receipts, &std::get<ir::ProviderItemReceipts>(*b),
                              [](auto const* x, auto const* y) {
                                  return x->kind == y->kind && x->item_id == y->item_id;
                              });
    return true;
}
template <class Equal>
inline bool adaptation_equal(ir::MessageOwnerRecord const* a, ir::MessageOwnerRecord const* b,
                             Equal equal) noexcept {
    if (a->protocol_adaptation.index() != b->protocol_adaptation.index())
        return false;
    if (auto* flag = std::get_if<bool>(&a->protocol_adaptation))
        return *flag == std::get<bool>(b->protocol_adaptation);
    if (auto* raw = std::get_if<ir::Json>(&a->protocol_adaptation))
        return equal(raw, &std::get<ir::Json>(b->protocol_adaptation));
    return true;
}
// History visibility/cache guards are semantic facts even when their
// original annotations live in the owner record. Only these facts may
// prevent projection reuse; revision/diagnostic changes alone do not.
inline bool model_context_equal(ir::Message const* a, ir::Message const* b) noexcept {
    if (ir::invalid_model_context(a) != ir::invalid_model_context(b) ||
        ir::authored_tool_context(a) != ir::authored_tool_context(b))
        return false;
    if (a->semantic_kind != "pal_prompt_context")
        return true;
    if (ir::context_author(a) != ir::context_author(b) ||
        ir::context_scope_empty(a) != ir::context_scope_empty(b))
        return false;
    constexpr std::string_view omitted =
        "reference:memory.prompt.default:memory_current_summary:Conversation summary";
    return (a->owner.context.text(ir::ContextField::key) == omitted) ==
           (b->owner.context.text(ir::ContextField::key) == omitted);
}
enum class MessageEquality { record, model };
template <class Equal, class MetadataEqual>
inline bool message_equal_with(ir::Message const* a, ir::Message const* b, Equal equal,
                               MetadataEqual metadata_equal,
                               MessageEquality scope = MessageEquality::record) noexcept {
    if (a == b)
        return true;
    return a->role == b->role && a->message_id == b->message_id && a->state == b->state &&
           a->semantic_kind == b->semantic_kind && a->prompt_region == b->prompt_region &&
           a->instruction_scope == b->instruction_scope && a->controls == b->controls &&
           metadata_equal(&a->metadata, &b->metadata) &&
           (scope == MessageEquality::model
                ? model_context_equal(a, b)
                : (context_record_equal(&a->owner, &b->owner, equal) &&
                   commitments_equal(&a->owner.committed_items, &b->owner.committed_items, equal) &&
                   adaptation_equal(&a->owner, &b->owner, equal) &&
                   optional_equal(&a->owner.legacy_recovery_replay,
                                  &b->owner.legacy_recovery_replay, equal) &&
                   optional_equal(&a->owner.provider_diagnostics, &b->owner.provider_diagnostics,
                                  equal) &&
                   optional_equal(&a->owner.legacy_effort_record, &b->owner.legacy_effort_record,
                                  equal) &&
                   optional_equal(&a->owner.legacy_continuity_record,
                                  &b->owner.legacy_continuity_record, equal) &&
                   conversation_equal(&a->owner.conversation.origin, &b->owner.conversation.origin,
                                      equal) &&
                   conversation_equal(&a->owner.conversation.timestamp,
                                      &b->owner.conversation.timestamp, equal) &&
                   conversation_equal(&a->owner.conversation.continuity_id,
                                      &b->owner.conversation.continuity_id, equal) &&
                   a->owner.conversation.prompt.fields.size() ==
                       b->owner.conversation.prompt.fields.size() &&
                   sequence_equal(&a->owner.conversation.prompt.fields,
                                  &b->owner.conversation.prompt.fields,
                                  [equal](auto const* x, auto const* y) {
                                      return x->field == y->field &&
                                             conversation_equal(&x->value, &y->value, equal);
                                  }) &&
                   optional_equal(&a->owner.conversation.legacy_sender,
                                  &b->owner.conversation.legacy_sender, equal) &&
                   optional_equal(&a->owner.conversation.source_metadata,
                                  &b->owner.conversation.source_metadata, equal) &&
                   optional_equal(&a->owner.conversation.legacy_control,
                                  &b->owner.conversation.legacy_control, equal) &&
                   interjection_sources_equal(&a->owner.conversation.sources,
                                              &b->owner.conversation.sources, equal) &&
                   summary_archive_equal(&a->owner.conversation.archive_reference,
                                         &b->owner.conversation.archive_reference, equal) &&
                   optional_equal(
                       &a->owner.conversation.text_summary, &b->owner.conversation.text_summary,
                       [equal](auto const* x, auto const* y) {
                           return x->kind == y->kind && equal(&x->document, &y->document);
                       }))) &&
           optional_equal(
               &a->replay, &b->replay,
               [equal](auto const* x, auto const* y) { return replay_equal_with(x, y, equal); }) &&
           a->parts.size() == b->parts.size() &&
           sequence_equal(&a->parts, &b->parts, [equal](auto const* x, auto const* y) {
               return part_equal_with(x, y, equal);
           });
}
inline bool message_equal(ir::Message const* a, ir::Message const* b) noexcept {
    return message_equal_with(a, b, json_equal, json_equal);
}
inline bool frozen_message_equal(ir::Message const* a, ir::Message const* b) noexcept {
    return message_equal_with(a, b, frozen_json_equal, frozen_json_equal);
}
inline bool admitted(ir::Message const* message, SubmissionIds const* ids) noexcept {
    return message->state == ir::State::complete &&
           (ids->values.contains(message->message_id) ||
            message->semantic_kind == "pal_prompt_context");
}
// Publication derives protocol closure for each boundary once. A later
// submission never scans the already frozen intra-turn prefix.
struct ProtocolIndex {
    std::vector<std::uint8_t> closed;
    std::size_t complete_extent = 0;
};

}
}
