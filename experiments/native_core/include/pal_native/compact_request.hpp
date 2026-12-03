#pragma once
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::model::replay {
struct CompactOutputPin {
  std::shared_ptr<const ir::Json> value;
};
// Marker facts and the selected opaque prefix share immutable native lifetime.
struct CompactMarkerData {
  std::string endpoint, model;
  ir::Json fields;
  std::shared_ptr<const ir::Json> prefix;
};
struct CompactMarkerPin {
  std::shared_ptr<const CompactMarkerData> value;
};
// Message positions are relative to the inline suffix, independently of frozen L/R.
struct CompactMessageSlot {
  std::size_t position;
  std::string message_id;
  CompactOutputPin output;
  std::optional<ir::Json> prefix;
  CompactMarkerPin marker{};
};
inline ir::Status attach_compact_payload(ir::Json& shell, ir::Json const& output, std::optional<ir::Json> prefix, CompactMarkerPin sealed = {},
                                         std::string_view endpoint = {}, std::string_view model = {}) {
  if(!shell.is_object() || shell.size() != 1 || !shell.contains("_pal_compaction"))
    return ir::Error{ir::ErrorKind::schema, "invalid pinned compact seed envelope"};
  auto& marker = shell.at("_pal_compaction");
  if(sealed.value) {
    auto const& data = *sealed.value;
    if(prefix || !marker.is_object() || !marker.empty() || !data.prefix || data.endpoint != endpoint || data.model != model)
      return ir::Error{ir::ErrorKind::schema, "invalid sealed compact marker slot or route"};
    marker = data.fields;
    marker["covered_prefix"] = *data.prefix;
  } else if(prefix) {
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
inline ir::Status attach_compact_envelope(ir::Json& replay, ir::Json const& output, std::optional<ir::Json> prefix, CompactMarkerPin sealed = {}) {
  auto payload = replay.find("payload");
  if(payload == replay.end()) return ir::Error{ir::ErrorKind::schema, "missing compact replay payload"};
  std::string_view endpoint, model;
  if(sealed.value) {
    auto ep = replay.find("endpoint_id"), id = replay.find("model_id");
    if(ep == replay.end() || !ep->is_string() || id == replay.end() || !id->is_string())
      return ir::Error{ir::ErrorKind::schema, "missing compact replay route"};
    endpoint = *ep->get_ptr<const ir::Json::string_t*>();
    model = *id->get_ptr<const ir::Json::string_t*>();
  }
  return attach_compact_payload(*payload, output, std::move(prefix), std::move(sealed), endpoint, model);
}
inline ir::Status attach_compact_messages(ir::Json& messages, std::vector<CompactMessageSlot> slots) {
  if(!messages.is_array()) return ir::Error{ir::ErrorKind::schema, "missing pinned compact messages"};
  std::size_t next = 0;
  for(auto& slot : slots) {
    if(!slot.output.value || slot.position < next || slot.position >= messages.size())
      return ir::Error{ir::ErrorKind::schema, "invalid pinned compact position"};
    next = slot.position + 1;
    auto& message = messages[slot.position];
    auto id = message.find("message_id"), replay = message.find("replay");
    if(id == message.end() || *id != slot.message_id || replay == message.end() || !replay->contains("payload") || !replay->contains("wire_shape") ||
       replay->at("wire_shape") != "openai_response")
      return ir::Error{ir::ErrorKind::schema, "invalid pinned compact message"};
    if(auto error = attach_compact_envelope(*replay, *slot.output.value, std::move(slot.prefix), std::move(slot.marker))) return *error;
  }
  return {};
}
inline ir::Result<ir::Json> parse_request_envelope(std::string_view bytes, std::vector<CompactMessageSlot> slots) {
  auto parsed = ir::parse_json(bytes);
  if(slots.empty() || std::holds_alternative<ir::Error>(parsed)) return parsed;
  auto& envelope = std::get<ir::Json>(parsed);
  auto messages = envelope.find("messages");
  if(messages == envelope.end()) return ir::Error{ir::ErrorKind::schema, "missing pinned compact messages"};
  if(auto error = attach_compact_messages(*messages, std::move(slots))) return *error;
  return parsed;
}
}
