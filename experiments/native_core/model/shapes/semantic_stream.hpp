#pragma once
#include "pal_native/model_types.hpp"
#include "legacy_ir_adapter.hpp"
#include "model_failure.hpp"
#include "codec_values.hpp"
#include <algorithm>
#include <concepts>
#include <utility>
#include <limits>
#include <map>

namespace pal::native_v1::model::shapes {
struct ObservationBatch : ObservationBatchCore {
  using ObservationBatchCore::ObservationBatchCore;
  void add(Observation value) {
    if(auto error = add_result(std::move(value))) throw ir::SchemaError(*error);
  }
};
inline ir::Json parse_arguments(std::string_view raw) { return legacy_ir_value(parse_arguments_result(raw)); }
inline ir::ToolCall typed_call(std::string id, std::string name, ir::Json arguments) {
  return legacy_ir_value(typed_call_result(std::move(id), std::move(name), std::move(arguments)));
}
inline std::string message_text(ir::Message const& m) {
  std::string out;
  for(auto const& part : m.parts)
    if(auto* p = std::get_if<ir::Text>(&part)) out += p->text;
  return out;
}
// Request-owned typed semantic assembly. Provider arguments and signatures
// remain in the converter's private replay draft until their boundary seals.
// Legacy throwing codec adapter. The request owner and its transition
// authority are the typed core; remove this adapter when the shape decoders
// propagate explicit outcomes at every nested parser boundary.
struct SemanticDraft final : SemanticDraftCore {
  using SemanticDraftCore::SemanticDraftCore;
  Observation append(std::string delta) { return legacy_ir_value(append_result(std::move(delta))); }
  Observation reason(std::string delta, bool redacted = false) { return legacy_ir_value(reason_result(std::move(delta), redacted)); }
  ToolDelta call(ir::ToolCall value) { return legacy_ir_value(call_result(std::move(value))); }
  ItemCommitted commit(std::string id, ItemKind kind, std::optional<std::string> call_id = {}) {
    return legacy_ir_value(commit_result(std::move(id), kind, std::move(call_id)));
  }
  void identity(ir::Json const& object) {
    if(auto error = identity_result(object)) throw ir::SchemaError(*error);
  }
  void mark(ir::Finish value) {
    if(auto error = mark_result(value)) throw ir::SchemaError(*error);
  }
  bool matches(std::vector<ir::Part> const& parts) const { return legacy_ir_value(matches_result(parts)); }
  bool matches(SemanticDraft const& other) const { return legacy_ir_value(matches_result(other)); }
  ir::ResponseRef seal(EndpointConfig const& config, ir::Json replay, ir::Usage usage, std::optional<ir::Json> source = {}) && {
    return legacy_ir_value(std::move(*this).seal_result(config, std::move(replay), std::move(usage), std::move(source)));
  }
  ir::ResponseRef seal_empty_length(EndpointConfig const& config, ir::Json steps, ir::Usage usage) && {
    return legacy_ir_value(std::move(*this).seal_empty_length_result(config, std::move(steps), std::move(usage)));
  }
};

class StreamUsage : public StreamUsageCore {
public:
  using StreamUsageCore::StreamUsageCore;
  void input(ir::Json const& v, char const* key) {
    if(auto e = input_result(v, key)) throw ir::SchemaError(*e);
  }
  void output(ir::Json const& v, char const* key) {
    if(auto e = output_result(v, key)) throw ir::SchemaError(*e);
  }
  void cached(ir::Json const& v, char const* key, std::string path = {}) {
    if(auto e = cached_result(v, key, std::move(path))) throw ir::SchemaError(*e);
  }
  void write(ir::Json const& v, char const* key, std::string path = {}) {
    if(auto e = write_result(v, key, std::move(path))) throw ir::SchemaError(*e);
  }
  void reasoning(ir::Json const& v, char const* key, std::string path = {}) {
    if(auto e = reasoning_result(v, key, std::move(path))) throw ir::SchemaError(*e);
  }
  ir::Usage finish() const { return legacy_ir_value(finish_result()); }
};
}
