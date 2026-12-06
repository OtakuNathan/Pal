#pragma once
#include "submission.hpp"
#include "visibility.hpp"
#include "table_outcome.hpp"

namespace pal::native_v1::history {
namespace archive_detail {
inline ir::Json field(ir::Json const& object, std::string_view key, ir::Json fallback = nullptr) {
  auto found = object.find(key);
  return found == object.end() ? std::move(fallback) : *found;
}
inline ir::Json annotation(ir::Message const& message, ir::ConversationAnnotation const& value, std::string_view key, ir::Json fallback = nullptr) {
  if(auto* text = std::get_if<std::string>(&value)) return *text;
  if(auto* old = std::get_if<ir::Json>(&value)) return *old;
  return field(message.metadata, key, std::move(fallback));
}
inline std::string visible_text(ir::Message const& message) {
  std::string text;
  for(auto const& part : message.parts)
    if(auto* visible = std::get_if<ir::Text>(&part)) text.append(visible->text);
  return text;
}
inline ir::Json base(std::string turn, std::string id, ir::Json timestamp) {
  return {{"type", "message"}, {"message_id", std::move(id)}, {"turn_id", std::move(turn)}, {"timestamp", std::move(timestamp)}};
}
inline ir::Json user_row(ir::Json row, ir::Json origin, std::string text) {
  row["role"] = "user";
  row["origin"] = std::move(origin);
  row["text"] = std::move(text);
  return row;
}
enum class Sources { combined, expanded, invalid };
inline Sources interjections(ir::Json& records, std::string const& turn_id, ir::Message const& message) {
  auto const& stored = message.owner.conversation.sources;
  if(auto* typed = std::get_if<std::vector<ir::InterjectionProvenance>>(&stored)) {
    if(typed->empty() || !std::all_of(typed->begin(), typed->end(), [](auto const& source) { return source.conversation_text.has_value(); }))
      return Sources::combined;
    for(auto const& source : *typed)
      records.push_back(user_row(base(turn_id, source.message_id, field(source.source_metadata, "conversation_timestamp")), "user", *source.conversation_text));
    return Sources::expanded;
  }
  auto old = std::get_if<ir::Json>(&stored);
  auto value = old ? *old : field(message.metadata, "interjection_sources");
  if(!visibility::truthy(value)) return Sources::combined;
  if(!value.is_array()) return Sources::invalid;
  for(auto const& source : value) {
    if(!source.is_object()) return Sources::invalid;
    if(!source.contains("conversation_text")) return Sources::combined;
  }
  for(auto const& source : value) {
    auto id = field(source, "message_id");
    auto metadata = field(source, "metadata");
    auto text = field(source, "conversation_text");
    if(!id.is_string() || !metadata.is_object() || !text.is_string()) return Sources::invalid;
    records.push_back(user_row(base(turn_id, std::move(id.get_ref<std::string&>()), field(metadata, "conversation_timestamp")), "user",
                               std::move(text.get_ref<std::string&>())));
  }
  return Sources::expanded;
}
}

// Detached passive archive projection. The final redaction/preview masker
// consumes these minimal rows at the existing archive boundary. Do not export
// reasoning, tool arguments, structured output, replay, or unrelated metadata.
struct ArchiveProjection {
  ir::Json rows = ir::Json::array();
  // Frozen archive staging needs rows only. The same-capture checkpoint
  // also exports the exact stored summary identities for reconciliation.
  std::optional<std::set<std::string, std::less<>>> compact_ids;
};
inline TableOutcome project_archive_turn(ArchiveProjection& projection, std::string const& turn_id, ir::Json const& metadata, SubmissionSpan const& messages) {
  using namespace archive_detail;
  auto& records = projection.rows;
  if(!metadata.is_object()) return {TableCode::invalid, "archive source header unavailable"};
  auto replies = field(metadata, "conversation_replies", ir::Json::array());
  if(!replies.is_array()) return {TableCode::schema, "invalid conversation reply ledger"};
  auto tracking = visibility::truthy(field(metadata, "conversation_tracking"));
  std::set<std::string, std::less<>> message_ids;
  for(std::size_t i = 0; i < messages.size(); ++i) {
    auto const& message = messages.at(i);
    message_ids.insert(message.message_id);
    if(message.semantic_kind == "runtime_context_summary") {
      if(projection.compact_ids) {
        auto history = message.metadata.find("conversation_history");
        if(history != message.metadata.end()) {
          if(!history->is_object()) return {TableCode::schema, "invalid archive summary reference"};
          auto id = history->find("compact_op_id");
          if(id != history->end()) {
            // Legacy non-string scalars cannot match an outbox's string ID.
            // Containers previously made the set construction fail.
            if(id->is_object() || id->is_array()) return {TableCode::schema, "invalid archive summary reference"};
            if(id->is_string()) projection.compact_ids->insert(id->get<std::string>());
          }
        }
      }
      continue;
    }
    auto timestamp = annotation(message, message.owner.conversation.timestamp, "conversation_timestamp");
    if(message.role == ir::Role::user && (message.semantic_kind == "user_request" || message.semantic_kind == "user_interjection")) {
      auto origin = annotation(message, message.owner.conversation.origin, "conversation_origin", field(metadata, "conversation_input_kind", "unknown"));
      if(origin == "proactive") continue;
      auto sources = interjections(records, turn_id, message);
      if(sources == Sources::invalid) return {TableCode::schema, "invalid archive interjection provenance"};
      if(sources == Sources::expanded) continue;
      auto text = visible_text(message);
      if(!text.empty()) records.push_back(user_row(base(turn_id, message.message_id, timestamp), std::move(origin), std::move(text)));
    } else if(message.role == ir::Role::assistant && replies.empty() && !tracking) {
      auto text = visible_text(message);
      if(text.empty()) continue;
      auto row = base(turn_id, message.message_id, timestamp);
      row["role"] = "assistant";
      row["origin"] = "legacy_model_text";
      row["text"] = std::move(text);
      records.push_back(std::move(row));
    } else if(message.role == ir::Role::tool) {
      for(auto const& part : message.parts) {
        auto* result = std::get_if<ir::ToolResult>(&part);
        if(!result) continue;
        auto row = base(turn_id, message.message_id + ":" + result->call_id, timestamp);
        row["role"] = "tool";
        row["tool_name"] = result->name;
        row["call_id"] = result->call_id;
        row["ok"] = result->ok;
        row["status"] = result->status;
        row["preview_only"] = !result->snapshot_refs.empty();
        row["text"] = result->content;
        if(!result->snapshot_refs.empty()) {
          auto refs = ir::Json::array();
          for(auto const& ref : result->snapshot_refs)
            refs.push_back({{"snapshot_id", ref.snapshot_id},
                            {"path", ref.path},
                            {"digest", ref.digest},
                            {"size_bytes", ref.size_bytes},
                            {"origin_call_id", ref.origin_call_id},
                            {"coverage", ref.coverage}});
          row["_preview_refs"] = std::move(refs);
        }
        records.push_back(std::move(row));
      }
    }
  }
  for(auto const& reply : replies) {
    if(!reply.is_object()) return {TableCode::schema, "invalid conversation reply record"};
    auto source = field(reply, "source_message_id");
    if(!source.is_string() || !message_ids.contains(source.get_ref<std::string const&>())) continue;
    auto id = field(reply, "message_id");
    auto text = field(reply, "text");
    if(!id.is_string() || !text.is_string()) return {TableCode::schema, "invalid conversation reply record"};
    records.push_back({{"type", "message"},
                       {"role", "assistant"},
                       {"turn_id", turn_id},
                       {"message_id", std::move(id)},
                       {"timestamp", field(reply, "timestamp")},
                       {"origin", "channel_submission"},
                       {"partial", visibility::truthy(field(reply, "partial"))},
                       {"text", std::move(text)}});
  }
  return {};
}
}
