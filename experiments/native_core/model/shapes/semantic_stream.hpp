#pragma once
#include "pal_native/model_types.hpp"
#include "legacy_ir_adapter.hpp"
#include "model_failure.hpp"
#include "semantic_draft.hpp"
#include <algorithm>
#include <concepts>
#include <utility>
#include <limits>
#include <map>

namespace pal::native_v1::model::shapes {
inline bool semantic_terminal(Observation const& o) noexcept {
  return std::holds_alternative<Completed>(o) || std::holds_alternative<Failure>(o) || std::holds_alternative<Cancelled>(o);
}

// Most wire events produce a single observation. Allocate the tail only
// when an event commits multiple semantic receipts, preserving their order.
struct ObservationBatch {
  Observation first = Activity{};
  std::vector<Observation> tail;
  ObservationBatch() = default;
  template <class T>
    requires std::constructible_from<Observation, T>
  ObservationBatch(T&& value) : first(std::forward<T>(value)) {}
  void add(Observation value) {
    if(std::holds_alternative<Activity>(value)) return;
    if(semantic_terminal(tail.empty() ? first : tail.back())) throw ir::SchemaError("observation after semantic terminal");
    if(std::holds_alternative<Activity>(first)) first = std::move(value);
    else tail.push_back(std::move(value));
  }
};

inline ir::Json parse_arguments(std::string_view raw) {
  auto value = legacy_ir_value(ir::parse_json(raw.empty() ? "{}" : raw));
  if(!value.is_object()) throw ir::SchemaError("tool arguments must be an object");
  return value;
}
inline ir::ToolCall typed_call(std::string id, std::string name, ir::Json arguments) {
  if(blank(id) || blank(name) || !arguments.is_object()) throw ir::SchemaError("invalid tool call");
  return {std::move(id), std::move(name), std::move(arguments)};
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

// Partial usage snapshots must merge by field rather than treating a missing
// counter as zero. The shape assigns the accounting convention and exact wire
// names; there is no provider switch in this accumulator.
class StreamUsage {
  struct Field {
    std::optional<std::int64_t> value;
    std::string wire;
  };
  Field input_, output_, cached_, write_, reasoning_;
  bool exclusive_;
  static std::int64_t number(ir::Json const& v) {
    if(v.is_number_unsigned()) {
      auto n = v.get<std::uint64_t>();
      if(n > std::uint64_t(std::numeric_limits<std::int64_t>::max())) throw ir::SchemaError("provider counter overflow");
      return static_cast<std::int64_t>(n);
    }
    if(!v.is_number_integer() || v.get<std::int64_t>() < 0) throw ir::SchemaError("invalid usage counter");
    return v.get<std::int64_t>();
  }
  static void read(Field& f, ir::Json const& object, char const* key, std::string path = {}) {
    auto it = object.find(key);
    if(it == object.end() || it->is_null()) return;
    f.value = number(*it);
    f.wire = path.empty() ? key : std::move(path);
  }

public:
  explicit StreamUsage(bool exclusive) : exclusive_(exclusive) {}
  void input(ir::Json const& v, char const* key) { read(input_, v, key); }
  void output(ir::Json const& v, char const* key) { read(output_, v, key); }
  void cached(ir::Json const& v, char const* key, std::string path = {}) { read(cached_, v, key, std::move(path)); }
  void write(ir::Json const& v, char const* key, std::string path = {}) { read(write_, v, key, std::move(path)); }
  void reasoning(ir::Json const& v, char const* key, std::string path = {}) { read(reasoning_, v, key, std::move(path)); }
  ir::Usage finish() const {
    ir::Usage u;
    auto apply = [&](Field const& f, std::int64_t& value, char const* name) {
      if(!f.value) return;
      value = *f.value;
      u.reported_fields.emplace_back(name);
      u.raw_counters.push_back({f.wire, *f.value});
    };
    apply(input_, u.input_tokens, "input_tokens");
    apply(output_, u.output_tokens, "output_tokens");
    apply(cached_, u.cached_input_tokens, "cached_input_tokens");
    apply(write_, u.cache_write_input_tokens, "cache_write_input_tokens");
    apply(reasoning_, u.reasoning_tokens, "reasoning_tokens");
    u.reasoning_tokens_reported = reasoning_.value.has_value();
    u.raw_input_tokens = input_.value;
    u.reported = !u.reported_fields.empty();
    u.final = u.reported;
    if(!u.reported) return u;
    u.input_accounting = exclusive_ ? "exclusive_cache" : "inclusive_cache";
    auto limit = std::numeric_limits<std::int64_t>::max();
    if(u.cache_write_input_tokens > limit - u.cached_input_tokens) throw ir::SchemaError("usage cache overflow");
    auto cached = u.cached_input_tokens + u.cache_write_input_tokens;
    if(input_.value) {
      if(exclusive_) {
        if(u.input_tokens > limit - cached) throw ir::SchemaError("usage input overflow");
        u.uncached_input_tokens = u.input_tokens;
        u.input_tokens += cached;
      } else {
        if(cached > u.input_tokens) throw ir::SchemaError("cache counters exceed total input");
        u.uncached_input_tokens = u.input_tokens - cached;
      }
    }
    return u;
  }
};

}
