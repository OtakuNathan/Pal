#pragma once
#include "model_failure.hpp"
#include <set>
#include <limits>
namespace pal::native_v1::model::shapes {
inline bool blank(std::string_view s) { return s.find_first_not_of(" \t\r\n\v\f") == s.npos; }
inline bool replay_identity(ir::Replay const& replay, EndpointConfig const& config) {
  return replay.shape.value == config.shape.value && replay.endpoint_id == config.endpoint_id && replay.model_id == config.model_id && !replay.source_payload;
}
inline Failure invalid_shape_request(std::string diagnostic) {
  auto value = failure(FailureKind::invalid_request, Extent::not_submitted, std::move(diagnostic));
  value.ir_error = ir::ErrorKind::schema;
  return value;
}
inline Failure invalid_shape_response(std::string diagnostic) {
  auto value = failure(FailureKind::protocol, Extent::submitted, std::move(diagnostic));
  value.ir_error = ir::ErrorKind::schema;
  return value;
}
// Shape features select the supported semantic request contract before I/O.
// Unknown policies and parts fail closed rather than becoming weaker requests.
struct SemanticFeatures {
  bool tools = false, reasoning = false;
};
inline std::optional<Failure> validate_messages(EndpointConfig const& config, ir::MessageBatch const& messages, SemanticFeatures features) {
  if(!messages) return invalid_shape_request("missing message batch");
  for(auto const& m : *messages) {
    if((m.role == ir::Role::tool && !features.tools) || m.state != ir::State::complete || m.instruction_scope != ir::Scope::persistent)
      return failure(FailureKind::unsupported, Extent::not_submitted, "native converter message feature not yet implemented");
    // Committed item evidence is local metadata, not wire authority.
    if(!m.metadata.empty() &&
       (m.role != ir::Role::assistant || m.metadata.size() != 1 || !m.metadata.contains("committed_items") || !m.metadata.at("committed_items").is_array()))
      return failure(FailureKind::unsupported, Extent::not_submitted, "native converter metadata feature not yet implemented");
    if(m.replay && (m.role != ir::Role::assistant || !replay_identity(*m.replay, config)))
      return failure(FailureKind::unsupported, Extent::not_submitted, "native converter replay lineage not supported");
    std::set<std::string_view> calls;
    for(auto const& part : m.parts) {
      if(std::holds_alternative<ir::Text>(part) && m.role != ir::Role::tool) continue;
      if(features.tools && m.role == ir::Role::assistant)
        if(auto* call = std::get_if<ir::ToolCall>(&part)) {
          if(blank(call->call_id) || blank(call->name) || !call->arguments.is_object() || !calls.insert(call->call_id).second)
            return invalid_shape_request("invalid tool history");
          continue;
        }
      if(features.tools && m.role == ir::Role::tool)
        if(auto* result = std::get_if<ir::ToolResult>(&part)) {
          if(blank(result->call_id) || blank(result->name) || !calls.insert(result->call_id).second) return invalid_shape_request("invalid result history");
          continue;
        }
      if(features.reasoning && m.role == ir::Role::assistant && m.replay && std::holds_alternative<ir::Reasoning>(part)) continue;
      return failure(FailureKind::unsupported, Extent::not_submitted, "native converter part feature not yet implemented");
    }
  }
  return {};
}
inline std::optional<Failure> validate_basic(EndpointConfig const& config, ir::RequestRef const& request, SemanticFeatures features = {}) {
  if(!request) return invalid_shape_request("missing model request");
  auto const& r = *request;
  auto const& p = r.policy;
  if(!r.messages || !p.max_output_tokens) return invalid_shape_request("invalid prompt");
  if((!features.tools && !r.tools.empty()) || !r.request_instructions.empty() || !r.metadata.empty() ||
     (!features.reasoning && p.thinking_level && *p.thinking_level != ir::Thinking::off) || (!features.reasoning && p.thinking_budget_tokens) ||
     p.reasoning_context || p.thinking_selection != ir::ThinkingSelection::configured ||
     (p.tool_choice != "auto" && p.tool_choice != "omit" && (!features.tools || (p.tool_choice != "required" && p.tool_choice != "none"))))
    return failure(FailureKind::unsupported, Extent::not_submitted, "native converter feature not yet implemented");
  if(r.tools.empty() && p.tool_choice == "required")
    return failure(FailureKind::unsupported, Extent::not_submitted, "required tool choice without definitions");
  std::set<std::string_view> names;
  for(auto const& tool : r.tools)
    if(blank(tool.name) || !tool.input_schema.is_object() || !names.insert(tool.name).second) return invalid_shape_request("invalid tool definition");
  return validate_messages(config, r.messages, features);
}
inline std::variant<std::int64_t, Failure> counter_result(ir::Json const& j, char const* key) {
  if(!j.is_object()) return invalid_shape_response("expected provider object");
  auto found = j.find(key);
  if(found == j.end()) return invalid_shape_response("missing provider counter");
  auto const& v = *found;
  if(v.is_number_unsigned()) {
    auto n = v.get<std::uint64_t>();
    if(n > std::uint64_t(std::numeric_limits<std::int64_t>::max())) return invalid_shape_response("provider counter overflow");
    return static_cast<std::int64_t>(n);
  }
  if(!v.is_number_integer() || v.get<std::int64_t>() < 0) return invalid_shape_response("invalid provider counter");
  return v.get<std::int64_t>();
}
inline CountResult decode_count_value(ir::Json value, char const* field) noexcept {
  if(!value.is_object()) return invalid_shape_response("expected provider object");
  if(auto error = value.find("error"); error != value.end() && !error->is_null()) return provider_failure(std::move(value));
  auto count = counter_result(value, field);
  if(auto* failed = std::get_if<Failure>(&count)) return std::move(*failed);
  return Counted{static_cast<std::uint64_t>(std::get<std::int64_t>(count))};
}
}
