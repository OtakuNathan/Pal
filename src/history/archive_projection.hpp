#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "submission.hpp"
#include "visibility.hpp"
#include "table_outcome.hpp"
#include "../security/archive_redaction.hpp"

namespace pal::native_v1::history {
struct ArchiveIdentity {
    std::string id;
    ir::Json timestamp;
};
struct ArchiveRecordIndex {
    std::uint64_t token{};
    std::vector<ArchiveIdentity> identities;
    std::vector<std::string> compact_ids;
};
// The same visibility predicate emits either full archival rows or only
// the first occurrence of each identity and its legacy comparison stamp.
// The row producer is invoked synchronously, and never in index mode.
struct ArchiveProjection {
    [[nodiscard]] TableOutcome append(std::string const* turn_id,
                                      TurnConversationRecord const* conversation,
                                      SubmissionSpan messages);
    ir::Json rows = ir::Json::array();
    std::optional<std::set<std::string, std::less<>>> compact_ids;
    bool identities_only = false;
    std::vector<ArchiveIdentity> identities;
    std::set<std::string, std::less<>> seen;
    void emit_identity(std::string id, ir::Json timestamp) {
        if (seen.insert(id).second)
            identities.push_back({transfer::move(id), transfer::move(timestamp)});
    }
    template <class Produce> void emit(std::string id, ir::Json timestamp, Produce produce) {
        if (identities_only)
            emit_identity(transfer::move(id), transfer::move(timestamp));
        else if (seen.insert(id).second)
            rows.push_back(produce(transfer::move(id), transfer::move(timestamp)));
    }
    [[nodiscard]] TableOutcome finalize() {
        // First-occurrence selection already happened before producing a body.
        // A masking refusal publishes no archive rows.
        using security::ArchiveRedactionFailure;
        for (auto row_it = (rows).begin(); row_it != (rows).end(); ++row_it) {
            auto* row = &*row_it;
            auto* original = &(*row)["text"].get_ref<std::string&>();
            auto result = security::redact_archive_text(*original);
            if (auto* error = std::get_if<ArchiveRedactionFailure>(&result)) {
                if (*error == ArchiveRedactionFailure::resource_limit)
                    return {TableCode::limit, "archive text redaction exceeds resource bound"};
                if (*error == ArchiveRedactionFailure::pattern_unavailable)
                    return {TableCode::unsupported, "archive text redaction unavailable"};
                return {TableCode::schema, "archive text redaction refused invalid text"};
            }
            auto text = std::get<std::string>(transfer::move(result));
            auto changed = text != *original;
            original->assign(transfer::move(text));
            wire_json::put(row, "redacted", changed);
        }
        // UTF-8 byte order preserves Unicode string order. Legacy non-string
        // timestamps remain with the explicit portable comparison edge.
        // Sort indices so that large documents stay put during comparisons.
        std::vector<std::size_t> order;
        order.reserve(rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto const* timestamp = &rows[i]["timestamp"];
            if (!timestamp->is_string() || timestamp->get_ref<std::string const&>().empty())
                return {};
            order.push_back(i);
        }
        auto earlier = [this](std::size_t a, std::size_t b) {
            return rows[a]["timestamp"].get_ref<std::string const&>() <
                   rows[b]["timestamp"].get_ref<std::string const&>();
        };
        if (!std::ranges::is_sorted(order, earlier)) {
            std::ranges::stable_sort(order, earlier);
            auto sorted = ir::Json::array();
            sorted.get_ref<ir::Json::array_t&>().reserve(order.size());
            for (auto i : order)
                sorted.push_back(std::exchange(rows[i], {}));
            wire_json::replace(&rows, transfer::move(sorted));
        }

        return {};
    }
};
namespace archive_detail {
inline ir::Json field(ir::Json const* object, std::string_view key, ir::Json fallback) {
    auto found = object->find(key);
    return found == object->end() ? transfer::move(fallback) : *found;
}
inline ir::Json field(ir::Json const* object, std::string_view key) {
    return field(object, key, nullptr);
}

inline ir::Json annotation(ir::Message const* message, ir::ConversationAnnotation const* value,
                           std::string_view key, ir::Json fallback) {
    if (auto* text = std::get_if<std::string>(value))
        return *text;
    if (auto* old = std::get_if<ir::Json>(value))
        return *old;
    return field(&message->metadata, key, transfer::move(fallback));
}
inline std::string visible_text(ir::Message const* message) {
    std::string text;
    for (auto part = message->parts.begin(); part != message->parts.end(); ++part)
        if (auto* visible = std::get_if<ir::Text>(&*part))
            text.append(visible->text);
    return text;
}
inline bool has_visible_text(ir::Message const* message) {
    for (auto part = message->parts.begin(); part != message->parts.end(); ++part)
        if (auto* text = std::get_if<ir::Text>(&*part); text && !text->text.empty())
            return true;
    return false;
}
inline ir::Json base(std::string turn, std::string id, ir::Json timestamp) {
    return {{"type", "message"},
            {"message_id", transfer::move(id)},
            {"turn_id", transfer::move(turn)},
            {"timestamp", transfer::move(timestamp)}};
}
inline ir::Json user_row(ir::Json row, ir::Json origin, std::string text) {
    wire_json::put(&row, "role", "user");
    wire_json::put(&row, "origin", transfer::move(origin));
    wire_json::put(&row, "text", transfer::move(text));
    return row;
}
// Match both historical delivery formats, longest first. This is a
// synchronous projection of the existing result, not a new snapshot owner.
inline void omit_snapshot_hint(std::string* text, std::string_view hint) {
    constexpr std::string_view replacement = "[External snapshot omitted; archived preview only.]";
    for (std::size_t at = 0;; at += replacement.size()) {
        at = text->find(hint, at);
        if (at == std::string::npos)
            break;
        text->replace(at, hint.size(), replacement);
    }
}
inline std::string archive_preview(ir::ToolResult const* result) {
    constexpr std::string_view legacy_suffix =
        "\nImmutable captured output, not current source state. "
        "Locate relevant lines with rg -n; if file size is unknown, inspect it with wc -lc. "
        "Read bounded ranges with read_file. For oversized lines, use run_shell to extract "
        "bounded character/byte fragments from this file rather than copying it again. "
        "Query again if current state is needed; do not replay side-effecting operations merely to refresh output.";
    auto text = result->content;
    for (auto ref = result->snapshot_refs.cbegin(); ref != result->snapshot_refs.cend(); ++ref) {
        auto hint = "Output snapshot: " + ref->path + "\nCoverage: " + ref->coverage + ".";
        auto legacy = hint;
        legacy.append(legacy_suffix);
        omit_snapshot_hint(&text, legacy);
        omit_snapshot_hint(&text, hint);
    }
    return text;
}
enum class Sources { combined, expanded, invalid };
inline Sources interjections(ArchiveProjection* projection, std::string const* turn_id,
                             ir::Message const* message) {
    auto const* stored = &message->owner.conversation.sources;
    if (auto* typed = std::get_if<std::vector<ir::InterjectionProvenance>>(stored)) {
        if (typed->empty())
            return Sources::combined;
        for (auto it = typed->begin(); it != typed->end(); ++it)
            if (!it->conversation_text)
                return Sources::combined;
        for (auto source = (*typed).cbegin(); source != (*typed).cend(); ++source)
            projection->emit(
                source->message_id, field(&source->source_metadata, "conversation_timestamp"),
                [turn_id, source](auto id, auto timestamp) {
                    return user_row(base(*turn_id, transfer::move(id), transfer::move(timestamp)),
                                    "user", *source->conversation_text);
                });
        return Sources::expanded;
    }
    auto old = std::get_if<ir::Json>(stored);
    auto found = message->metadata.find("interjection_sources");
    auto* value = old ? old : found != message->metadata.end() ? std::addressof(*found) : nullptr;
    if (!value || !visibility::truthy(&*value))
        return Sources::combined;
    if (!value->is_array())
        return Sources::invalid;
    for (auto source = (*value).cbegin(); source != (*value).cend(); ++source) {
        if (!source->is_object())
            return Sources::invalid;
        if (!source->contains("conversation_text"))
            return Sources::combined;
    }
    for (auto source = (*value).cbegin(); source != (*value).cend(); ++source) {
        auto id = source->find("message_id"), metadata = source->find("metadata"),
             text = source->find("conversation_text");
        if (id == source->end() || !id->is_string() || metadata == source->end() ||
            !metadata->is_object() || text == source->end() || !text->is_string())
            return Sources::invalid;
        projection->emit(id->get<std::string>(), field(&*metadata, "conversation_timestamp"),
                         [turn_id, text](auto key, auto timestamp) {
                             return user_row(
                                 base(*turn_id, transfer::move(key), transfer::move(timestamp)),
                                 "user", text->get<std::string>());
                         });
    }
    return Sources::expanded;
}
}

// Detached passive archive projection. Snapshot hints are masked locally;
// finalize() masks credentials before the detached rows cross the boundary.
// Do not export reasoning, tool arguments, structured output, replay, or snapshot metadata.
inline TableOutcome ArchiveProjection::append(std::string const* turn_id,
                                              TurnConversationRecord const* conversation,
                                              SubmissionSpan messages) {
    auto* projection = this;
    using namespace archive_detail;
    if (std::holds_alternative<ir::Json>(conversation->replies))
        return {TableCode::schema, "invalid conversation reply ledger"};
    auto* replies = std::get_if<ConversationReplies>(&conversation->replies);
    auto tracking = conversation->tracked();
    std::set<std::string, std::less<>> message_ids;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        auto const* message = messages.at(i);
        message_ids.insert(message->message_id);
        if (message->semantic_kind == "runtime_context_summary") {
            if (projection->compact_ids) {
                auto const* archive = &message->owner.conversation.archive_reference;
                if (auto* typed = std::get_if<ir::SummaryArchiveRecord>(archive)) {
                    if (auto* identity = std::get_if<std::string>(&typed->compact_op_id))
                        projection->compact_ids->insert(*identity);
                    else if (auto* legacy = std::get_if<ir::Json>(&typed->compact_op_id);
                             legacy && (legacy->is_object() || legacy->is_array()))
                        return {TableCode::schema, "invalid archive summary reference"};
                } else {
                    if (std::holds_alternative<ir::Json>(*archive))
                        return {TableCode::schema, "invalid archive summary reference"};
                    // A legacy unclassified summary keeps the original field rather
                    // than weakening model admission by treating it as owner data.
                    auto history = message->metadata.find("conversation_history");
                    if (history != message->metadata.end()) {
                        if (!history->is_object())
                            return {TableCode::schema, "invalid archive summary reference"};
                        auto id = history->find("compact_op_id");
                        if (id != history->end()) {
                            if (id->is_object() || id->is_array())
                                return {TableCode::schema, "invalid archive summary reference"};
                            if (id->is_string())
                                projection->compact_ids->insert(id->get<std::string>());
                        }
                    }
                }
            }
            continue;
        }
        auto timestamp = annotation(message, &message->owner.conversation.timestamp,
                                    "conversation_timestamp", nullptr);
        if (message->role == ir::Role::user && (message->semantic_kind == "user_request" ||
                                                message->semantic_kind == "user_interjection")) {
            auto origin =
                annotation(message, &message->owner.conversation.origin, "conversation_origin",
                           conversation_value(&conversation->input_kind, "unknown"));
            if (origin == "proactive")
                continue;
            auto sources = interjections(projection, turn_id, message);
            if (sources == Sources::invalid)
                return {TableCode::schema, "invalid archive interjection provenance"};
            if (sources == Sources::expanded)
                continue;
            if (has_visible_text(message))
                projection->emit(message->message_id, transfer::move(timestamp),
                                 [turn_id, message, origin = &origin](auto id, auto stamp) {
                                     return user_row(
                                         base(*turn_id, transfer::move(id), transfer::move(stamp)),
                                         std::exchange(*origin, {}), visible_text(message));
                                 });
        } else if (message->role == ir::Role::assistant && (!replies || replies->empty()) &&
                   !tracking) {
            if (!has_visible_text(message))
                continue;
            projection->emit(message->message_id, transfer::move(timestamp),
                             [turn_id, message](auto id, auto stamp) {
                                 auto row =
                                     base(*turn_id, transfer::move(id), transfer::move(stamp));
                                 wire_json::put(&row, "role", "assistant");
                                 wire_json::put(&row, "origin", "legacy_model_text");
                                 wire_json::put(&row, "text", visible_text(message));
                                 return row;
                             });
        } else if (message->role == ir::Role::tool) {
            for (auto part = message->parts.begin(); part != message->parts.end(); ++part) {
                auto* result = std::get_if<ir::ToolResult>(&*part);
                if (!result)
                    continue;
                projection->emit(
                    message->message_id + ":" + result->call_id, timestamp,
                    [turn_id, result](auto id, auto stamp) {
                        auto row = base(*turn_id, transfer::move(id), transfer::move(stamp));
                        wire_json::put(&row, "role", "tool");
                        wire_json::put(&row, "tool_name", result->name);
                        wire_json::put(&row, "call_id", result->call_id);
                        wire_json::put(&row, "ok", result->ok);
                        wire_json::put(&row, "status", result->status);
                        wire_json::put(&row, "preview_only", !result->snapshot_refs.empty());
                        wire_json::put(&row, "text", archive_preview(&*result));
                        return row;
                    });
            }
        }
    }
    if (!replies)
        return {};
    auto emit_reply = [projection, turn_id](std::string id, ir::Json timestamp, bool partial,
                                            std::string_view text) {
        projection->emit(transfer::move(id), transfer::move(timestamp),
                         [turn_id, partial, text](auto key, auto stamp) -> ir::Json {
                             return {{"type", "message"},
                                     {"role", "assistant"},
                                     {"turn_id", *turn_id},
                                     {"message_id", transfer::move(key)},
                                     {"timestamp", transfer::move(stamp)},
                                     {"origin", "channel_submission"},
                                     {"partial", partial},
                                     {"text", text}};
                         });
    };
    for (auto reply = (*replies).cbegin(); reply != (*replies).cend(); ++reply) {
        if (auto* typed = std::get_if<ConversationReply>(&*reply)) {
            if (message_ids.contains(typed->source))
                emit_reply(typed->id, conversation_value(&typed->timestamp),
                           conversation_flag(&typed->partial), typed->text);
            continue;
        }
        auto const* old = &std::get<ir::Json>(*reply);
        if (!old->is_object())
            return {TableCode::schema, "invalid conversation reply record"};
        auto source = field(old, "source_message_id");
        if (!source.is_string() || !message_ids.contains(source.get_ref<std::string const&>()))
            continue;
        auto id = old->find("message_id"), text = old->find("text");
        if (id == old->end() || !id->is_string() || text == old->end() || !text->is_string())
            return {TableCode::schema, "invalid conversation reply record"};
        auto partial = field(old, "partial");
        emit_reply(id->get<std::string>(), field(old, "timestamp"), visibility::truthy(&partial),
                   text->get_ref<std::string const&>());
    }
    return {};
}
inline TableOutcome project_archive_turn(ArchiveProjection* projection, std::string const* turn_id,
                                         TurnConversationRecord const* conversation,
                                         SubmissionSpan const* messages) {
    return projection->append(turn_id, conversation, *messages);
}
}
