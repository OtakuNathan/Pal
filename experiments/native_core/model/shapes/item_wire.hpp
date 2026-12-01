#pragma once
#include "basic_http_backend.hpp"

namespace pal::native_v1::model::shapes {

// Stable provider item identity; the semantic draft owns the typed commits.
inline std::string provider_item_id(SemanticDraft const& draft, ir::Json const& item, std::size_t index) {
  if(auto it = item.find("id"); it != item.end() && !it->is_null()) {
    auto id = it->get<std::string>();
    if(!id.empty()) return id;
  }
  return draft.response.message.message_id + ":" + std::to_string(index);
}
inline void validate_item_identity(SemanticDraft const& draft, ir::Json const& before, ir::Json const& after, std::size_t index) {
  if(provider_item_id(draft, before, index) != provider_item_id(draft, after, index)) throw ir::SchemaError("provider item identity changed");
}
inline bool nonnull(ir::Json const& value, char const* name) {
  auto it = value.find(name);
  return it != value.end() && !it->is_null();
}
inline bool has_evidence(ir::Json const& value, char const* name) {
  auto it = value.find(name);
  return it != value.end() && !it->is_null() && !it->empty();
}
inline void event_identity(http::SseEvent const& frame, std::string const& type) {
  if(!frame.event.empty() && frame.event != "message" && frame.event != type) throw ir::SchemaError("SSE event identity mismatch");
}
}
