#pragma once
#include "codec_values.hpp"
#include <map>

// All inputs are untrusted wire values. Propagate typed failures before
// accessing fields or mutating a published response. Local JSON/part borrows
// below never survive an owner turn or escape the decoder.
namespace pal::native_v1::model::shapes {
#define COMPLETION_REQUIRE(condition, diagnostic)                                                                                                              \
  do {                                                                                                                                                         \
    if(!(condition)) return semantic_error(diagnostic);                                                                                                        \
  } while(false)
#define COMPLETION_STATUS(expression)                                                                                                                          \
  do {                                                                                                                                                         \
    if(auto error = (expression)) return *error;                                                                                                               \
  } while(false)
#define COMPLETION_TRY(name, expression)                                                                                                                       \
  auto name##_result = (expression);                                                                                                                           \
  if(auto* error = std::get_if<ir::Error>(&name##_result)) return *error;                                                                                      \
  auto name = std::move(std::get<0>(name##_result))
#define COMPLETION_DISCARD(expression)                                                                                                                         \
  do {                                                                                                                                                         \
    auto result = (expression);                                                                                                                                \
    if(auto* error = std::get_if<ir::Error>(&result)) return *error;                                                                                           \
  } while(false)

inline ir::Result<ir::ToolCall> completion_call(ir::Json const& value) {
  COMPLETION_STATUS(require_fields_result(value, {"id", "type", "function"}));
  COMPLETION_REQUIRE(!present(value, "type") || value.at("type") == "function", "unsupported completion tool type");
  COMPLETION_REQUIRE(value.contains("function"), "missing completion tool function");
  auto const& fn = value.at("function");
  COMPLETION_STATUS(require_fields_result(fn, {"name", "arguments"}));
  COMPLETION_TRY(id, required_text(value, "id"));
  COMPLETION_TRY(name, required_text(fn, "name"));
  ir::Json args = ir::Json::object();
  if(present(fn, "arguments")) {
    COMPLETION_TRY(decoded, decode_arguments_result(fn.at("arguments")));
    args = std::move(decoded);
  }
  return typed_call_result(std::move(id), std::move(name), std::move(args));
}
inline ir::Status read_completion_message(SemanticDraftCore& draft, ir::Json const& message) {
  COMPLETION_STATUS(require_fields_result(message, {"role", "content", "reasoning_content", "tool_calls"}));
  COMPLETION_REQUIRE(message.contains("role") && message.at("role") == "assistant", "non-assistant completion response");
  if(present(message, "reasoning_content")) {
    COMPLETION_TRY(reasoning, required_text(message, "reasoning_content"));
    COMPLETION_DISCARD(draft.reason_result(std::move(reasoning)));
  }
  if(present(message, "content")) {
    auto const& content = message.at("content");
    if(content.is_string()) COMPLETION_DISCARD(draft.append_result(content.get<std::string>()));
    else if(content.is_array()) {
      for(auto const& block : content) {
        COMPLETION_STATUS(require_fields_result(block, {"type", "text"}));
        COMPLETION_REQUIRE(block.contains("type") && (block.at("type") == "text" || block.at("type") == "output_text"), "unsupported completion block");
        COMPLETION_TRY(text, required_text(block, "text"));
        COMPLETION_DISCARD(draft.append_result(std::move(text)));
      }
    } else return semantic_error("invalid completion content");
  }
  if(present(message, "tool_calls")) {
    auto const& calls = message.at("tool_calls");
    COMPLETION_REQUIRE(calls.is_array(), "invalid completion tool list");
    for(auto const& call : calls) {
      COMPLETION_TRY(typed, completion_call(call));
      COMPLETION_DISCARD(draft.call_result(std::move(typed)));
    }
  }
  return {};
}
inline ir::Result<ir::Finish> completion_finish(std::string const& value, bool has_tools) {
  if(value == "length") return ir::Finish::length;
  if(value == "content_filter") return ir::Finish::content_filter;
  if(value == "tool_calls" || value == "stop") return value == "tool_calls" || has_tools ? ir::Finish::tool_calls : ir::Finish::stop;
  return semantic_error("unsupported completion finish");
}
class CompletionDecoder final {
  SemanticDraftCore draft;
  StreamUsageCore usage{false};
  ir::Json message = ir::Json::object();
  std::map<std::int64_t, ir::Json> tools;
  std::map<std::string, std::int64_t> indices;
  ir::Status counters(ir::Json const& v) {
    if(v.is_null()) return {};
    COMPLETION_STATUS(require_fields_result(v, {"prompt_tokens", "completion_tokens", "total_tokens", "prompt_tokens_details", "completion_tokens_details"}));
    COMPLETION_STATUS(usage.input_result(v, "prompt_tokens"));
    COMPLETION_STATUS(usage.output_result(v, "completion_tokens"));
    if(auto it = v.find("prompt_tokens_details"); it != v.end() && !it->is_null()) {
      COMPLETION_STATUS(require_fields_result(*it, {"cached_tokens"}));
      COMPLETION_STATUS(usage.cached_result(*it, "cached_tokens", "prompt_tokens_details.cached_tokens"));
    }
    if(auto it = v.find("completion_tokens_details"); it != v.end() && !it->is_null()) {
      COMPLETION_STATUS(require_fields_result(*it, {"reasoning_tokens"}));
      COMPLETION_STATUS(usage.reasoning_result(*it, "reasoning_tokens", "completion_tokens_details.reasoning_tokens"));
    }
    return {};
  }
  ir::Status tool_deltas(ir::Json const& value) {
    COMPLETION_REQUIRE(value.is_array(), "invalid completion tool deltas");
    COMPLETION_REQUIRE(value.empty() || !draft.finish_reason(), "tool delta after finish");
    for(auto const& item : value) {
      COMPLETION_STATUS(require_fields_result(item, {"index", "id", "type", "function"}));
      std::string id;
      if(present(item, "id")) {
        COMPLETION_TRY(received, required_text(item, "id"));
        id = std::move(received);
      }
      std::int64_t index;
      if(present(item, "index")) {
        COMPLETION_TRY(received, required_counter(item, "index"));
        index = received;
      } else if(!id.empty()) {
        if(auto it = indices.find(id); it != indices.end()) index = it->second;
        else {
          COMPLETION_REQUIRE(tools.empty() || tools.rbegin()->first != std::numeric_limits<std::int64_t>::max(), "tool index overflow");
          index = tools.empty() ? 0 : tools.rbegin()->first + 1;
        }
      } else return semantic_error("missing tool delta identity");
      COMPLETION_REQUIRE(tools.contains(index) || tools.size() < 128, "tool call limit");
      // Owned by the same stream writer; neither map entry escapes.
      auto& target = tools.try_emplace(index, ir::Json::object()).first->second;
      if(!id.empty()) {
        COMPLETION_REQUIRE(!blank(id) && (!present(target, "id") || target.at("id") == id), "tool call id changed");
        auto [it, inserted] = indices.emplace(id, index);
        COMPLETION_REQUIRE(inserted || it->second == index, "tool call id changed index");
        target["id"] = id;
      }
      if(present(item, "type")) {
        COMPLETION_REQUIRE(item.at("type") == "function", "unsupported completion tool delta");
        target["type"] = "function";
      }
      for(auto it = item.begin(); it != item.end(); ++it) {
        if(it.key() == "index" || it.key() == "id" || it.key() == "function" || it.key() == "type") continue;
        if(!it->is_null() || !target.contains(it.key())) target[it.key()] = *it;
      }
      if(present(item, "function")) {
        auto const& fn = item.at("function");
        COMPLETION_STATUS(require_fields_result(fn, {"name", "arguments"}));
        auto& dest = target["function"];
        if(dest.is_null()) dest = ir::Json::object();
        if(present(fn, "name")) {
          COMPLETION_TRY(name, required_text(fn, "name"));
          dest["name"] = merge_name(dest.value("name", std::string{}), name);
        }
        if(present(fn, "arguments")) {
          auto const& args = fn.at("arguments");
          if(args.is_string()) {
            auto& raw = dest["arguments"];
            if(raw.is_null()) raw = "";
            COMPLETION_REQUIRE(raw.is_string(), "mixed tool argument representations");
            raw.get_ref<std::string&>() += args.get_ref<std::string const&>();
          } else if(args.is_object() && !dest.contains("arguments")) dest["arguments"] = args;
          else return semantic_error("invalid tool argument delta representation");
        }
        for(auto it = fn.begin(); it != fn.end(); ++it)
          if(it.key() != "name" && it.key() != "arguments" && (!it->is_null() || !dest.contains(it.key()))) dest[it.key()] = *it;
      }
    }
    return {};
  }
  ir::Result<ObservationBatchCore> feed_result(EndpointConfig const& config, http::SseEvent const& event) {
    if(event.data == "[DONE]") return ObservationBatchCore(std::move(*this).finish(config));
    COMPLETION_TRY(v, ir::parse_json(event.data));
    if(present(v, "error")) return ObservationBatchCore(provider_failure(std::move(v)));
    COMPLETION_STATUS(draft.identity_result(v));
    if(auto it = v.find("usage"); it != v.end()) COMPLETION_STATUS(counters(*it));
    COMPLETION_REQUIRE(v.contains("choices"), "missing completion choices");
    auto const& choices = v.at("choices");
    COMPLETION_REQUIRE(choices.is_array() && choices.size() <= 1, "one completion choice required");
    if(choices.empty()) return ObservationBatchCore(Activity{});
    auto const& choice = choices[0];
    COMPLETION_REQUIRE(choice.is_object(), "invalid completion choice");
    if(choice.contains("index")) {
      COMPLETION_TRY(index, required_counter(choice, "index"));
      COMPLETION_REQUIRE(index == 0, "invalid completion choice index");
    }
    ObservationBatchCore observations;
    if(present(choice, "delta")) {
      auto const& delta = choice.at("delta");
      COMPLETION_STATUS(require_fields_result(delta, {"role", "content", "reasoning_content", "tool_calls"}));
      if(present(delta, "role")) {
        COMPLETION_REQUIRE(delta.at("role") == "assistant", "invalid completion role");
        message["role"] = "assistant";
      }
      auto append = [&](char const* key, bool reasoning) -> ir::Status {
        if(!delta.contains(key)) return {};
        auto const& value = delta.at(key);
        if(value.is_null()) {
          if(!message.contains(key)) message[key] = nullptr;
          return {};
        }
        COMPLETION_REQUIRE(value.is_string(), "invalid completion text delta");
        auto text = value.get<std::string>();
        auto& cumulative = message[key];
        if(cumulative.is_null()) cumulative = "";
        COMPLETION_REQUIRE(cumulative.is_string(), "invalid accumulated completion text");
        COMPLETION_TRY(observed, reasoning ? draft.reason_result(std::move(text)) : draft.append_result(std::move(text)));
        if(auto* delta = std::get_if<TextDelta>(&observed)) cumulative.get_ref<std::string&>() += delta->text;
        if(auto* delta = std::get_if<ReasoningDelta>(&observed)) cumulative.get_ref<std::string&>() += delta->text;
        return observations.add_result(std::move(observed));
      };
      COMPLETION_STATUS(append("reasoning_content", true));
      COMPLETION_STATUS(append("content", false));
      if(delta.contains("tool_calls")) {
        if(present(delta, "tool_calls")) COMPLETION_STATUS(tool_deltas(delta.at("tool_calls")));
        if(tools.empty() && !message.contains("tool_calls")) message["tool_calls"] = ir::Json::array();
      }
      for(auto it = delta.begin(); it != delta.end(); ++it)
        if(it.key() != "role" && it.key() != "content" && it.key() != "reasoning_content" && it.key() != "tool_calls" &&
           (!it->is_null() || !message.contains(it.key())))
          message[it.key()] = *it;
    } else COMPLETION_REQUIRE(!choice.contains("message"), "unexpected complete message in delta stream");
    if(present(choice, "finish_reason")) {
      COMPLETION_TRY(raw, required_text(choice, "finish_reason"));
      COMPLETION_TRY(reason, completion_finish(raw, !tools.empty()));
      if(!draft.finish_reason() && reason == ir::Finish::tool_calls) {
        for(auto const& [index, tool] : tools) {
          (void)index;
          COMPLETION_TRY(call, completion_call(tool));
          COMPLETION_TRY(observed, draft.call_result(std::move(call)));
          COMPLETION_STATUS(observations.add_result(std::move(observed)));
        }
      }
      COMPLETION_STATUS(draft.mark_result(reason));
    }
    return observations;
  }
  ir::Result<ir::ResponseRef> finish_result(EndpointConfig const& config) && {
    message["role"] = "assistant";
    if(!tools.empty()) {
      message["tool_calls"] = ir::Json::array();
      for(auto& [index, tool] : tools) {
        (void)index;
        message["tool_calls"].push_back(std::move(tool));
      }
    }
    std::optional<ir::Json> source;
    if(draft.finish_reason() && (*draft.finish_reason() == ir::Finish::length || *draft.finish_reason() == ir::Finish::content_filter) && !tools.empty()) {
      source = ir::Json{{"message", message}};
      message.erase("tool_calls");
    }
    SemanticDraftCore replay(draft.message_id());
    COMPLETION_STATUS(read_completion_message(replay, message));
    COMPLETION_TRY(matches, replay.matches_result(draft));
    COMPLETION_REQUIRE(matches, "completion replay semantics changed");
    COMPLETION_TRY(accounting, usage.finish_result());
    return std::move(draft).seal_result(config, {{"message", std::move(message)}}, std::move(accounting), std::move(source));
  }
  static ir::Result<ir::ResponseRef> decode_result(EndpointConfig const& config, ir::Json value, std::string message_id) {
    COMPLETION_REQUIRE(value.is_object() && value.contains("choices"), "missing completion choices");
    auto const& choices = value.at("choices");
    COMPLETION_REQUIRE(choices.is_array() && choices.size() == 1, "one completion choice required");
    auto const& choice = choices[0];
    COMPLETION_REQUIRE(choice.is_object() && choice.contains("message"), "missing completion message");
    auto message = choice.at("message");
    COMPLETION_REQUIRE(message.is_object(), "invalid completion message");
    COMPLETION_REQUIRE(!present(message, "tool_calls") || message.at("tool_calls").is_array(), "invalid completion tool list");
    COMPLETION_TRY(raw, required_text(choice, "finish_reason"));
    COMPLETION_TRY(reason, completion_finish(raw, present(message, "tool_calls") && !message.at("tool_calls").empty()));
    std::optional<ir::Json> source;
    if((reason == ir::Finish::length || reason == ir::Finish::content_filter) && present(message, "tool_calls") && !message.at("tool_calls").empty()) {
      source = ir::Json{{"message", message}};
      message.erase("tool_calls");
    }
    CompletionDecoder decoder(std::move(message_id));
    COMPLETION_STATUS(decoder.draft.identity_result(value));
    if(auto it = value.find("usage"); it != value.end()) COMPLETION_STATUS(decoder.counters(*it));
    COMPLETION_STATUS(read_completion_message(decoder.draft, message));
    COMPLETION_STATUS(decoder.draft.mark_result(reason));
    COMPLETION_TRY(accounting, decoder.usage.finish_result());
    return std::move(decoder.draft).seal_result(config, {{"message", std::move(message)}}, std::move(accounting), std::move(source));
  }

public:
  explicit CompletionDecoder(std::string id) : draft(std::move(id)) {}
  ObservationBatchCore feed(EndpointConfig const& config, http::SseEvent const& event) {
    auto result = feed_result(config, event);
    if(auto* error = std::get_if<ir::Error>(&result)) return ir_protocol_failure(*error);
    return std::move(std::get<0>(result));
  }
  Observation finish(EndpointConfig const& config) && { return response_observation(std::move(*this).finish_result(config)); }
  static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
    if(present(value, "error")) return provider_failure(std::move(value));
    return response_observation(decode_result(config, std::move(value), std::move(id)));
  }
};
#undef COMPLETION_REQUIRE
#undef COMPLETION_STATUS
#undef COMPLETION_TRY
#undef COMPLETION_DISCARD
}
