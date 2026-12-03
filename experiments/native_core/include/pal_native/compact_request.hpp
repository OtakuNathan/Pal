#pragma once
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::model::replay {
struct CompactOutputPin {
  std::shared_ptr<const ir::Json> value;
};
// Message positions are relative to the inline suffix, independently of frozen L/R.
struct CompactMessageSlot {
  std::size_t position;
  std::string message_id;
  CompactOutputPin output;
  std::optional<ir::Json> prefix;
};
inline ir::Status attach_compact_payload(ir::Json& shell, ir::Json const& output, std::optional<ir::Json> prefix) {
  if(!shell.is_object() || shell.size() != 1 || !shell.contains("_pal_compaction"))
    return ir::Error{ir::ErrorKind::schema, "invalid pinned compact seed envelope"};
  auto& marker = shell.at("_pal_compaction");
  if(prefix) {
    auto slot = marker.find("covered_prefix");
    if(slot == marker.end() || !slot->is_array() || !slot->empty()) return ir::Error{ir::ErrorKind::schema, "invalid pinned compact prefix slot"};
    *slot = std::move(*prefix);
  }
  auto full = ir::Json::object();
  full["output"] = output;
  full["_pal_compaction"] = std::move(marker);
  shell = std::move(full);
  return {};
}
inline ir::Result<ir::Json> parse_request_envelope(std::string_view bytes, std::vector<CompactMessageSlot> slots) {
  auto parsed = ir::parse_json(bytes);
  if(slots.empty() || std::holds_alternative<ir::Error>(parsed)) return parsed;
  auto& envelope = std::get<ir::Json>(parsed);
  auto messages = envelope.find("messages");
  if(messages == envelope.end() || !messages->is_array()) return ir::Error{ir::ErrorKind::schema, "missing pinned compact messages"};
  std::size_t next = 0;
  for(auto& slot : slots) {
    if(!slot.output.value || slot.position < next || slot.position >= messages->size())
      return ir::Error{ir::ErrorKind::schema, "invalid pinned compact position"};
    next = slot.position + 1;
    auto& message = (*messages)[slot.position];
    auto id = message.find("message_id"), replay = message.find("replay");
    if(id == message.end() || *id != slot.message_id || replay == message.end() || !replay->contains("payload") || !replay->contains("wire_shape") ||
       replay->at("wire_shape") != "openai_response")
      return ir::Error{ir::ErrorKind::schema, "invalid pinned compact message"};
    if(auto error = attach_compact_payload(replay->at("payload"), *slot.output.value, std::move(slot.prefix))) return *error;
  }
  return parsed;
}
}
