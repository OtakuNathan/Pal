#pragma once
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
    ir::Json rows = ir::Json::array();
    std::optional<std::set<std::string, std::less<>>> compact_ids;
    bool identities_only = false;
    std::vector<ArchiveIdentity> identities;
    std::set<std::string, std::less<>> seen;
    void emit_identity(std::string id, ir::Json timestamp) {
        if (seen.insert(id).second)
            identities.push_back({std::move(id), std::move(timestamp)});
    }
    template <class Produce> void emit(std::string id, ir::Json timestamp, Produce produce) {
        if (identities_only)
            emit_identity(std::move(id), std::move(timestamp));
        else if (seen.insert(id).second)
            rows.push_back(produce(std::move(id), std::move(timestamp)));
    }
    [[nodiscard]] TableOutcome finalize() {
        // First-occurrence selection already happened before producing a body.
        // A masking refusal publishes no archive rows.
        using security::ArchiveRedactionFailure;
        for (auto& row : rows) {
            auto& original = row["text"].get_ref<std::string&>();
            auto result = security::redact_archive_text(original);
            if (auto* error = std::get_if<ArchiveRedactionFailure>(&result)) {
                if (*error == ArchiveRedactionFailure::resource_limit)
                    return {TableCode::limit, "archive text redaction exceeds resource bound"};
                if (*error == ArchiveRedactionFailure::pattern_unavailable)
                    return {TableCode::unsupported, "archive text redaction unavailable"};
                return {TableCode::schema, "archive text redaction refused invalid text"};
            }
            auto text = std::move(std::get<std::string>(result));
            auto changed = text != original;
            original = std::move(text);
            row["redacted"] = changed;
        }
        // UTF-8 byte order preserves Unicode string order. Legacy non-string
        // timestamps remain with the explicit portable comparison edge.
        if (std::all_of(rows.begin(), rows.end(), [](auto const& row) {
                auto const& timestamp = row["timestamp"];
                return timestamp.is_string() &&
                       !timestamp.template get_ref<std::string const&>().empty();
            })) {
            std::stable_sort(rows.begin(), rows.end(), [](auto const& a, auto const& b) {
                return a["timestamp"].template get_ref<std::string const&>() <
                       b["timestamp"].template get_ref<std::string const&>();
            });
        }
        return {};
    }
};
namespace archive_detail {
inline ir::Json field(ir::Json const& object, std::string_view key, ir::Json fallback = nullptr) {
    auto found = object.find(key);
    return found == object.end() ? std::move(fallback) : *found;
}
inline ir::Json annotation(ir::Message const& message, ir::ConversationAnnotation const& value,
                           std::string_view key, ir::Json fallback = nullptr) {
    if (auto* text = std::get_if<std::string>(&value))
        return *text;
    if (auto* old = std::get_if<ir::Json>(&value))
        return *old;
    return field(message.metadata, key, std::move(fallback));
}
inline std::string visible_text(ir::Message const& message) {
    std::string text;
    for (auto const& part : message.parts)
        if (auto* visible = std::get_if<ir::Text>(&part))
            text.append(visible->text);
    return text;
}
inline bool has_visible_text(ir::Message const& message) {
    return std::any_of(message.parts.begin(), message.parts.end(), [](auto const& part) {
        auto* text = std::get_if<ir::Text>(&part);
        return text && !text->text.empty();
    });
}
inline ir::Json base(std::string turn, std::string id, ir::Json timestamp) {
    return {{"type", "message"},
            {"message_id", std::move(id)},
            {"turn_id", std::move(turn)},
            {"timestamp", std::move(timestamp)}};
}
inline ir::Json user_row(ir::Json row, ir::Json origin, std::string text) {
    row["role"] = "user";
    row["origin"] = std::move(origin);
    row["text"] = std::move(text);
    return row;
}
// Match both historical delivery formats, longest first. This is a
// synchronous projection of the existing result, not a new snapshot owner.
inline void omit_snapshot_hint(std::string& text, std::string_view hint) {
    constexpr std::string_view replacement = "[External snapshot omitted; archived preview only.]";
    for (std::size_t at = 0; (at = text.find(hint, at)) != std::string::npos;
         at += replacement.size())
        text.replace(at, hint.size(), replacement);
}
inline std::string archive_preview(ir::ToolResult const& result) {
    constexpr std::string_view legacy_suffix =
        "\nImmutable captured output, not current source state. "
        "Locate relevant lines with rg -n; if file size is unknown, inspect it with wc -lc. "
        "Read bounded ranges with read_file. For oversized lines, use run_shell to extract "
        "bounded character/byte fragments from this file rather than copying it again. "
        "Query again if current state is needed; do not replay side-effecting operations merely to refresh output.";
    auto text = result.content;
    for (auto const& ref : result.snapshot_refs) {
        auto hint = "Output snapshot: " + ref.path + "\nCoverage: " + ref.coverage + ".";
        auto legacy = hint;
        legacy.append(legacy_suffix);
        omit_snapshot_hint(text, legacy);
        omit_snapshot_hint(text, hint);
    }
    return text;
}
enum class Sources { combined, expanded, invalid };
inline Sources interjections(ArchiveProjection& projection, std::string const& turn_id,
                             ir::Message const& message) {
    auto const& stored = message.owner.conversation.sources;
    if (auto* typed = std::get_if<std::vector<ir::InterjectionProvenance>>(&stored)) {
        if (typed->empty() || !std::all_of(typed->begin(), typed->end(), [](auto const& source) {
                return source.conversation_text.has_value();
            }))
            return Sources::combined;
        for (auto const& source : *typed)
            projection.emit(source.message_id,
                            field(source.source_metadata, "conversation_timestamp"),
                            [&](auto id, auto timestamp) {
                                return user_row(base(turn_id, std::move(id), std::move(timestamp)),
                                                "user", *source.conversation_text);
                            });
        return Sources::expanded;
    }
    auto old = std::get_if<ir::Json>(&stored);
    auto found = message.metadata.find("interjection_sources");
    auto* value = old ? old : found != message.metadata.end() ? std::addressof(*found) : nullptr;
    if (!value || !visibility::truthy(*value))
        return Sources::combined;
    if (!value->is_array())
        return Sources::invalid;
    for (auto const& source : *value) {
        if (!source.is_object())
            return Sources::invalid;
        if (!source.contains("conversation_text"))
            return Sources::combined;
    }
    for (auto const& source : *value) {
        auto id = source.find("message_id"), metadata = source.find("metadata"),
             text = source.find("conversation_text");
        if (id == source.end() || !id->is_string() || metadata == source.end() ||
            !metadata->is_object() || text == source.end() || !text->is_string())
            return Sources::invalid;
        projection.emit(id->get<std::string>(), field(*metadata, "conversation_timestamp"),
                        [&](auto key, auto timestamp) {
                            return user_row(base(turn_id, std::move(key), std::move(timestamp)),
                                            "user", text->get<std::string>());
                        });
    }
    return Sources::expanded;
}
}

// Detached passive archive projection. Snapshot hints are masked locally;
// finalize() masks credentials before the detached rows cross the boundary.
// Do not export reasoning, tool arguments, structured output, replay, or snapshot metadata.
inline TableOutcome project_archive_turn(ArchiveProjection& projection, std::string const& turn_id,
                                         TurnConversationRecord const& conversation,
                                         SubmissionSpan const& messages) {
    using namespace archive_detail;
    if (std::holds_alternative<ir::Json>(conversation.replies))
        return {TableCode::schema, "invalid conversation reply ledger"};
    auto* replies = std::get_if<ConversationReplies>(&conversation.replies);
    auto tracking = conversation.tracked();
    std::set<std::string, std::less<>> message_ids;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        auto const& message = messages.at(i);
        message_ids.insert(message.message_id);
        if (message.semantic_kind == "runtime_context_summary") {
            if (projection.compact_ids) {
                auto const& archive = message.owner.conversation.archive_reference;
                if (auto* typed = std::get_if<ir::SummaryArchiveRecord>(&archive)) {
                    if (auto* identity = std::get_if<std::string>(&typed->compact_op_id))
                        projection.compact_ids->insert(*identity);
                    else if (auto* legacy = std::get_if<ir::Json>(&typed->compact_op_id);
                             legacy && (legacy->is_object() || legacy->is_array()))
                        return {TableCode::schema, "invalid archive summary reference"};
                } else {
                    if (std::holds_alternative<ir::Json>(archive))
                        return {TableCode::schema, "invalid archive summary reference"};
                    // A legacy unclassified summary keeps the original field rather
                    // than weakening model admission by treating it as owner data.
                    auto history = message.metadata.find("conversation_history");
                    if (history != message.metadata.end()) {
                        if (!history->is_object())
                            return {TableCode::schema, "invalid archive summary reference"};
                        auto id = history->find("compact_op_id");
                        if (id != history->end()) {
                            if (id->is_object() || id->is_array())
                                return {TableCode::schema, "invalid archive summary reference"};
                            if (id->is_string())
                                projection.compact_ids->insert(id->get<std::string>());
                        }
                    }
                }
            }
            continue;
        }
        auto timestamp =
            annotation(message, message.owner.conversation.timestamp, "conversation_timestamp");
        if (message.role == ir::Role::user && (message.semantic_kind == "user_request" ||
                                               message.semantic_kind == "user_interjection")) {
            auto origin =
                annotation(message, message.owner.conversation.origin, "conversation_origin",
                           conversation_value(conversation.input_kind, "unknown"));
            if (origin == "proactive")
                continue;
            auto sources = interjections(projection, turn_id, message);
            if (sources == Sources::invalid)
                return {TableCode::schema, "invalid archive interjection provenance"};
            if (sources == Sources::expanded)
                continue;
            if (has_visible_text(message))
                projection.emit(message.message_id, std::move(timestamp), [&](auto id, auto stamp) {
                    return user_row(base(turn_id, std::move(id), std::move(stamp)),
                                    std::move(origin), visible_text(message));
                });
        } else if (message.role == ir::Role::assistant && (!replies || replies->empty()) &&
                   !tracking) {
            if (!has_visible_text(message))
                continue;
            projection.emit(message.message_id, std::move(timestamp), [&](auto id, auto stamp) {
                auto row = base(turn_id, std::move(id), std::move(stamp));
                row["role"] = "assistant";
                row["origin"] = "legacy_model_text";
                row["text"] = visible_text(message);
                return row;
            });
        } else if (message.role == ir::Role::tool) {
            for (auto const& part : message.parts) {
                auto* result = std::get_if<ir::ToolResult>(&part);
                if (!result)
                    continue;
                projection.emit(message.message_id + ":" + result->call_id, timestamp,
                                [&](auto id, auto stamp) {
                                    auto row = base(turn_id, std::move(id), std::move(stamp));
                                    row["role"] = "tool";
                                    row["tool_name"] = result->name;
                                    row["call_id"] = result->call_id;
                                    row["ok"] = result->ok;
                                    row["status"] = result->status;
                                    row["preview_only"] = !result->snapshot_refs.empty();
                                    row["text"] = archive_preview(*result);
                                    return row;
                                });
            }
        }
    }
    if (!replies)
        return {};
    auto emit_reply = [&](std::string id, ir::Json timestamp, bool partial,
                          std::string const& text) {
        projection.emit(std::move(id), std::move(timestamp), [&](auto key, auto stamp) -> ir::Json {
            return {{"type", "message"},
                    {"role", "assistant"},
                    {"turn_id", turn_id},
                    {"message_id", std::move(key)},
                    {"timestamp", std::move(stamp)},
                    {"origin", "channel_submission"},
                    {"partial", partial},
                    {"text", text}};
        });
    };
    for (auto const& reply : *replies) {
        if (auto* typed = std::get_if<ConversationReply>(&reply)) {
            if (message_ids.contains(typed->source))
                emit_reply(typed->id, conversation_value(typed->timestamp),
                           conversation_flag(typed->partial), typed->text);
            continue;
        }
        auto const& old = std::get<ir::Json>(reply);
        if (!old.is_object())
            return {TableCode::schema, "invalid conversation reply record"};
        auto source = field(old, "source_message_id");
        if (!source.is_string() || !message_ids.contains(source.get_ref<std::string const&>()))
            continue;
        auto id = old.find("message_id"), text = old.find("text");
        if (id == old.end() || !id->is_string() || text == old.end() || !text->is_string())
            return {TableCode::schema, "invalid conversation reply record"};
        emit_reply(id->get<std::string>(), field(old, "timestamp"),
                   visibility::truthy(field(old, "partial")), text->get_ref<std::string const&>());
    }
    return {};
}
}
