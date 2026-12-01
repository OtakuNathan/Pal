#pragma once
#include "pal_native/model_types.hpp"
#include "legacy_ir_adapter.hpp"
#include "model_failure.hpp"
#include <algorithm>
#include <concepts>
#include <utility>
#include <limits>
#include <map>

namespace pal::native_v1::model::shapes {
inline bool semantic_terminal(Observation const& o) noexcept {
  return std::holds_alternative<Completed>(o) || std::holds_alternative<Failure>(o) || std::holds_alternative<Cancelled>(o);
}
inline bool blank(std::string_view s) { return s.find_first_not_of(" \t\r\n\v\f") == s.npos; }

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

inline void append_text_part(std::vector<ir::Part>& parts, std::string_view text) {
  if(text.empty()) return;
  if(!parts.empty())
    if(auto* previous = std::get_if<ir::Text>(&parts.back())) {
      previous->text.append(text);
      return;
    }
  parts.emplace_back(ir::Text{std::string(text)});
}
inline void append_reasoning_part(std::vector<ir::Part>& parts, std::string_view text, bool redacted = false) {
  if(text.empty() && !redacted) return;
  if(!parts.empty())
    if(auto* previous = std::get_if<ir::Reasoning>(&parts.back()); previous && previous->redacted == redacted) {
      previous->text.append(text);
      return;
    }
  parts.emplace_back(ir::Reasoning{std::string(text), redacted});
}
inline ir::Json parse_arguments(std::string_view raw) {
  auto value = legacy_ir_value(ir::parse_json(raw.empty() ? "{}" : raw));
  if(!value.is_object()) throw ir::SchemaError("tool arguments must be an object");
  return value;
}
inline ir::ToolCall typed_call(std::string id, std::string name, ir::Json arguments) {
  if(blank(id) || blank(name) || !arguments.is_object()) throw ir::SchemaError("invalid tool call");
  return {std::move(id), std::move(name), std::move(arguments)};
}
inline bool equivalent_json(ir::Json const& left, ir::Json const& right) {
  if(left.is_object() && right.is_object()) {
    if(left.size() != right.size()) return false;
    for(auto it = left.begin(); it != left.end(); ++it) {
      auto other = right.find(it.key());
      if(other == right.end() || !equivalent_json(*it, *other)) return false;
    }
    return true;
  }
  if(left.is_array() && right.is_array()) {
    if(left.size() != right.size()) return false;
    for(std::size_t i = 0; i < left.size(); ++i)
      if(!equivalent_json(left[i], right[i])) return false;
    return true;
  }
  return left == right;
}
inline bool equal_parts(std::vector<ir::Part> const& left, std::vector<ir::Part> const& right) {
  // Only ordinary assistant semantics are supported here. Normalize
  // adjacent text/reasoning segments but never reorder a tool call.
  auto normalize = [](std::vector<ir::Part> const& source) {
    std::vector<ir::Part> out;
    out.reserve(source.size());
    for(auto const& p : source) {
      if(auto* text = std::get_if<ir::Text>(&p)) append_text_part(out, text->text);
      else if(auto* reason = std::get_if<ir::Reasoning>(&p)) append_reasoning_part(out, reason->text, reason->redacted);
      else if(auto* call = std::get_if<ir::ToolCall>(&p)) out.emplace_back(*call);
      else throw ir::SchemaError("unsupported assistant replay part");
    }
    return out;
  };
  auto a = normalize(left), b = normalize(right);
  if(a.size() != b.size()) return false;
  for(std::size_t i = 0; i < a.size(); ++i) {
    if(a[i].index() != b[i].index()) return false;
    if(auto* x = std::get_if<ir::Text>(&a[i])) {
      if(x->text != std::get<ir::Text>(b[i]).text) return false;
    } else if(auto* x = std::get_if<ir::Reasoning>(&a[i])) {
      auto const& y = std::get<ir::Reasoning>(b[i]);
      if(x->text != y.text || x->redacted != y.redacted) return false;
    } else {
      auto const& call = std::get<ir::ToolCall>(a[i]);
      auto const& other = std::get<ir::ToolCall>(b[i]);
      if(call.call_id != other.call_id || call.name != other.name || !equivalent_json(call.arguments, other.arguments)) return false;
    }
  }
  return true;
}
inline std::string message_text(ir::Message const& m) {
  std::string out;
  for(auto const& part : m.parts)
    if(auto* p = std::get_if<ir::Text>(&part)) out += p->text;
  return out;
}
// Request-owned typed semantic assembly. Provider arguments and signatures
// remain in the converter's private replay draft until their boundary seals.
struct SemanticDraft {
  ir::Response response;
  std::optional<ir::Finish> finish;
  explicit SemanticDraft(std::string message_id) {
    response.message.role = ir::Role::assistant;
    response.message.message_id = std::move(message_id);
    response.message.metadata["committed_items"] = ir::Json::array();
  }
  Observation append(std::string delta) {
    if(delta.empty()) return Activity{};
    if(finish) throw ir::SchemaError("text after provider finish");
    append_text_part(response.message.parts, delta);
    return TextDelta{std::move(delta)};
  }
  Observation reason(std::string delta, bool redacted = false) {
    if(delta.empty() && !redacted) return Activity{};
    if(finish) throw ir::SchemaError("reasoning after provider finish");
    append_reasoning_part(response.message.parts, delta, redacted);
    return ReasoningDelta{std::move(delta), redacted};
  }
  bool has_tools() const noexcept {
    return std::any_of(response.message.parts.begin(), response.message.parts.end(), [](auto const& p) { return std::holds_alternative<ir::ToolCall>(p); });
  }
  ToolDelta call(ir::ToolCall value) {
    if(finish) throw ir::SchemaError("tool after provider finish");
    value = typed_call(std::move(value.call_id), std::move(value.name), std::move(value.arguments));
    for(auto const& p : response.message.parts)
      if(auto* tool = std::get_if<ir::ToolCall>(&p); tool && tool->call_id == value.call_id) throw ir::SchemaError("duplicate tool call id");
    response.message.parts.emplace_back(value);
    return {std::move(value)};
  }
  ItemCommitted commit(std::string id, ItemKind kind, std::optional<std::string> call_id = {}) {
    if(blank(id) || ((kind == ItemKind::tool_call) != bool(call_id))) throw ir::SchemaError("invalid item commitment");
    if(call_id && !std::any_of(response.message.parts.begin(), response.message.parts.end(), [&](auto const& p) {
         auto* call = std::get_if<ir::ToolCall>(&p);
         return call && call->call_id == *call_id;
       }))
      throw ir::SchemaError("unknown tool commitment");
    auto& items = response.message.metadata.at("committed_items");
    for(auto const& item : items)
      if(item.at("item_id") == id) throw ir::SchemaError("duplicate item identity");
    std::string_view name = kind == ItemKind::message     ? "message"
                            : kind == ItemKind::reasoning ? "reasoning"
                            : kind == ItemKind::tool_call ? "tool_call"
                                                          : "unknown";
    items.push_back({{"item_id", id}, {"item_kind", name}});
    return {std::move(id), kind, std::move(call_id)};
  }
  void identity(ir::Json const& v) {
    auto assign = [&](char const* key, std::string& target) {
      auto it = v.find(key);
      if(it == v.end() || it->is_null()) return;
      if(!it->is_string()) throw ir::SchemaError("invalid provider identity");
      auto const& value = it->get_ref<std::string const&>();
      if(value.empty()) return;
      if(!target.empty() && target != value) throw ir::SchemaError("provider identity changed inside stream");
      target = value;
    };
    assign("id", response.provider_generation_id);
    assign("model", response.returned_model);
    assign("service_tier", response.service_tier);
    assign("provider", response.actual_provider);
  }
  void mark(ir::Finish value) {
    if(finish && *finish != value) throw ir::SchemaError("provider finish changed");
    finish = value;
  }
  ir::ResponseRef seal(EndpointConfig const& config, ir::Json replay, ir::Usage usage, std::optional<ir::Json> source = {}) && {
    if(!finish || response.message.parts.empty()) throw ir::SchemaError("stream has no completed assistant parts");
    // A bounded tool pilot does not grant a call on a failed/truncated
    // terminal. Such source evidence requires its own recovery policy.
    if(has_tools() != (*finish == ir::Finish::tool_calls)) throw ir::SchemaError("tool finish contradicts semantic parts");
    response.finish_reason = *finish;
    response.message.state = ir::State::complete;
    response.message.replay = ir::Replay{config.shape, config.endpoint_id, config.model_id, std::move(replay), std::move(source)};
    response.usage = std::move(usage);
    return legacy_ir_value(ir::NativeValues::seal_response(std::move(response)));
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
inline bool replay_identity(ir::Replay const& replay, EndpointConfig const& config) {
  return replay.shape.value == config.shape.value && replay.endpoint_id == config.endpoint_id && replay.model_id == config.model_id && !replay.source_payload;
}
}
