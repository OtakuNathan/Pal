#pragma once
#include "codec_values.hpp"
#define SM_DEF "anthropic_block_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
#define ANTHROPIC_REQUIRE(condition, diagnostic)                                                                                                               \
  do {                                                                                                                                                         \
    if(!(condition)) return semantic_error(diagnostic);                                                                                                        \
  } while(false)
#define ANTHROPIC_STATUS(expression)                                                                                                                           \
  do {                                                                                                                                                         \
    if(auto error = (expression)) return *error;                                                                                                               \
  } while(false)
#define ANTHROPIC_TRY(name, expression)                                                                                                                        \
  auto name##_result = (expression);                                                                                                                           \
  if(auto* error = std::get_if<ir::Error>(&name##_result)) return *error;                                                                                      \
  auto name = std::move(std::get<0>(name##_result))

inline ir::Result<ir::ToolCall> anthropic_call(ir::Json const& block) {
  ANTHROPIC_STATUS(require_fields_result(block, {"type", "id", "name", "input"}));
  ANTHROPIC_REQUIRE(block.contains("type") && block.at("type") == "tool_use" && block.contains("input"), "invalid tool block");
  ANTHROPIC_TRY(id, required_text(block, "id"));
  ANTHROPIC_TRY(name, required_text(block, "name"));
  return typed_call_result(std::move(id), std::move(name), block.at("input"));
}
inline ir::Status anthropic_thinking(ir::Json const& block, bool open = false) {
  ANTHROPIC_STATUS(require_fields_result(block, {"type", "thinking", "signature"}));
  ANTHROPIC_REQUIRE(block.contains("thinking") && block.at("thinking").is_string(), "invalid thinking text");
  ANTHROPIC_REQUIRE(!present(block, "signature") || block.at("signature").is_string(), "invalid thinking signature");
  ANTHROPIC_REQUIRE(open || (present(block, "signature") && !blank(block.at("signature").get_ref<std::string const&>())),
                    "thinking block has no provider signature");
  return {};
}
inline ir::Status anthropic_redacted(ir::Json const& block) {
  ANTHROPIC_STATUS(require_fields_result(block, {"type", "data"}));
  ANTHROPIC_TRY(data, required_text(block, "data"));
  ANTHROPIC_REQUIRE(!blank(data), "empty redacted thinking");
  return {};
}
inline ir::Result<ObservationBatchCore> read_anthropic_block(SemanticDraftCore& draft, ir::Json const& block, std::size_t index, bool commit = true) {
  ANTHROPIC_TRY(type, required_text(block, "type"));
  ObservationBatchCore observations;
  ItemKind kind;
  std::optional<std::string> call_id;
  if(type == "text") {
    ANTHROPIC_STATUS(require_fields_result(block, {"type", "text"}));
    ANTHROPIC_TRY(text, required_text(block, "text"));
    ANTHROPIC_TRY(observed, draft.append_result(std::move(text)));
    ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
    kind = ItemKind::message;
  } else if(type == "thinking") {
    ANTHROPIC_STATUS(anthropic_thinking(block));
    ANTHROPIC_TRY(observed, draft.reason_result(block.at("thinking").get<std::string>()));
    ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
    kind = ItemKind::reasoning;
  } else if(type == "redacted_thinking") {
    ANTHROPIC_STATUS(anthropic_redacted(block));
    ANTHROPIC_TRY(observed, draft.reason_result("", true));
    ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
    kind = ItemKind::reasoning;
  } else if(type == "tool_use") {
    ANTHROPIC_TRY(call, anthropic_call(block));
    call_id = call.call_id;
    ANTHROPIC_TRY(observed, draft.call_result(std::move(call)));
    ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
    kind = ItemKind::tool_call;
  } else return semantic_error("unsupported messages response block");
  if(commit) {
    std::string id;
    if(call_id) id = *call_id;
    else {
      ANTHROPIC_TRY(value, item_identity_result(draft, block, index));
      id = std::move(value);
    }
    ANTHROPIC_TRY(observed, draft.commit_result(std::move(id), kind, std::move(call_id)));
    ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
  }
  return observations;
}
inline ir::Result<ir::Finish> anthropic_finish(std::string const& value, bool has_tools) {
  if(value == "end_turn" || value == "stop_sequence" || value == "tool_use")
    return value == "tool_use" || has_tools ? ir::Finish::tool_calls : ir::Finish::stop;
  if(value == "max_tokens") return ir::Finish::length;
  return semantic_error("unsupported message finish");
}
struct AnthropicBlockMachine final : jacquard::AnthropicBlockPhase::Machine<AnthropicBlockMachine> {
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, AnthropicBlockMachine&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(AnthropicBlockMachine::validate_rulebook());

class AnthropicDecoder final {
  using Phase = AnthropicBlockMachine;
  Phase phase;
  SemanticDraftCore draft;
  StreamUsageCore usage{true};
  ir::Json blocks = ir::Json::array();
  std::string tool_input;
  template <Phase::Event E> void transition() noexcept {
    if(!phase.dispatch<E>()) {
      std::fputs("native anthropic block phase invariant\n", stderr);
      std::terminate();
    }
  }
  ir::Status counters(ir::Json const& v) {
    if(v.is_null()) return {};
    ANTHROPIC_STATUS(require_fields_result(v, {"input_tokens", "output_tokens", "cache_read_input_tokens", "cache_creation_input_tokens"}));
    ANTHROPIC_STATUS(usage.input_result(v, "input_tokens"));
    ANTHROPIC_STATUS(usage.output_result(v, "output_tokens"));
    ANTHROPIC_STATUS(usage.cached_result(v, "cache_read_input_tokens"));
    return usage.write_result(v, "cache_creation_input_tokens");
  }
  ir::Result<ObservationBatchCore> feed_result(EndpointConfig const& config, http::SseEvent const& event) {
    ANTHROPIC_TRY(v, ir::parse_json(event.data));
    ANTHROPIC_TRY(type, required_text(v, "type"));
    ANTHROPIC_STATUS(event_identity_result(event, type));
    if(type == "error") return ObservationBatchCore(provider_failure(std::move(v)));
    if(type == "ping") return ObservationBatchCore(Activity{});
    if(type == "message_start") {
      ANTHROPIC_REQUIRE(phase.state() == Phase::State::WaitingStart && v.contains("message"), "invalid message start");
      auto const& msg = v.at("message");
      ANTHROPIC_REQUIRE(msg.is_object() && msg.contains("role") && msg.at("role") == "assistant" && msg.contains("content") && msg.at("content").is_array() &&
                            msg.at("content").empty(),
                        "unsupported message start");
      ANTHROPIC_STATUS(draft.identity_result(msg));
      if(auto it = msg.find("usage"); it != msg.end()) ANTHROPIC_STATUS(counters(*it));
      transition<Phase::Event::Start>();
      return ObservationBatchCore(Activity{});
    }
    ANTHROPIC_REQUIRE(phase.state() == Phase::State::BetweenBlocks || phase.state() == Phase::State::BlockOpen, "message event outside active stream");
    if(type == "content_block_start") {
      ANTHROPIC_TRY(index, required_counter(v, "index"));
      ANTHROPIC_REQUIRE(phase.state() == Phase::State::BetweenBlocks && !draft.finish_reason() && std::uint64_t(index) == blocks.size() &&
                            v.contains("content_block"),
                        "invalid block start");
      auto const& block = v.at("content_block");
      ANTHROPIC_TRY(kind, required_text(block, "type"));
      ObservationBatchCore observations;
      if(kind == "text") {
        ANTHROPIC_STATUS(require_fields_result(block, {"type", "text"}));
        ANTHROPIC_REQUIRE(block.contains("text") && block.at("text").is_string() && block.at("text").get_ref<std::string const&>().empty(),
                          "unsupported text start");
      } else if(kind == "thinking") {
        ANTHROPIC_STATUS(anthropic_thinking(block, true));
        ANTHROPIC_REQUIRE(block.at("thinking").get_ref<std::string const&>().empty(), "unsupported thinking start");
      } else if(kind == "redacted_thinking") {
        ANTHROPIC_STATUS(anthropic_redacted(block));
        ANTHROPIC_TRY(observed, draft.reason_result("", true));
        ANTHROPIC_STATUS(observations.add_result(std::move(observed)));
      } else if(kind == "tool_use") {
        auto parsed = anthropic_call(block);
        if(auto* error = std::get_if<ir::Error>(&parsed)) return *error;
        tool_input.clear();
      } else return semantic_error("unsupported block start");
      blocks.push_back(block);
      transition<Phase::Event::Open>();
      return observations;
    }
    if(type == "content_block_delta" || type == "content_block_stop") {
      ANTHROPIC_TRY(index, required_counter(v, "index"));
      ANTHROPIC_REQUIRE(phase.state() == Phase::State::BlockOpen && !blocks.empty() && std::uint64_t(index) == blocks.size() - 1, "invalid block index");
      // The block is the final, private, open array item; it has been validated
      // by Open and never leaves this synchronous owner operation.
      auto& block = blocks.back();
      auto kind = block.at("type").get<std::string>();
      if(type == "content_block_delta") {
        ANTHROPIC_REQUIRE(v.contains("delta"), "missing block delta");
        auto const& delta = v.at("delta");
        ANTHROPIC_TRY(delta_type, required_text(delta, "type"));
        Observation observed = Activity{};
        if(kind == "text" && delta_type == "text_delta") {
          ANTHROPIC_STATUS(require_fields_result(delta, {"type", "text"}));
          ANTHROPIC_TRY(text, required_text(delta, "text"));
          block.at("text").get_ref<std::string&>() += text;
          ANTHROPIC_TRY(value, draft.append_result(std::move(text)));
          observed = std::move(value);
        } else if(kind == "thinking" && delta_type == "thinking_delta") {
          ANTHROPIC_STATUS(require_fields_result(delta, {"type", "thinking"}));
          ANTHROPIC_TRY(text, required_text(delta, "thinking"));
          block.at("thinking").get_ref<std::string&>() += text;
          ANTHROPIC_TRY(value, draft.reason_result(std::move(text)));
          observed = std::move(value);
        } else if(kind == "thinking" && delta_type == "signature_delta") {
          ANTHROPIC_STATUS(require_fields_result(delta, {"type", "signature"}));
          ANTHROPIC_TRY(text, required_text(delta, "signature"));
          auto& signature = block["signature"];
          if(signature.is_null()) signature = "";
          signature.get_ref<std::string&>() += text;
        } else if(kind == "tool_use" && delta_type == "input_json_delta") {
          ANTHROPIC_STATUS(require_fields_result(delta, {"type", "partial_json"}));
          ANTHROPIC_REQUIRE(block.at("input").empty(), "mixed messages tool input representations");
          ANTHROPIC_TRY(text, required_text(delta, "partial_json"));
          tool_input += text;
        } else return semantic_error("delta does not match message block");
        transition<Phase::Event::Delta>();
        return ObservationBatchCore(std::move(observed));
      }
      ObservationBatchCore observations;
      ANTHROPIC_TRY(id, item_identity_result(draft, block, blocks.size() - 1));
      if(kind == "tool_use") {
        if(!tool_input.empty()) {
          ANTHROPIC_TRY(args, parse_arguments_result(tool_input));
          block["input"] = std::move(args);
        }
        ANTHROPIC_TRY(call, anthropic_call(block));
        auto call_id = call.call_id;
        ANTHROPIC_TRY(value, draft.call_result(std::move(call)));
        ANTHROPIC_STATUS(observations.add_result(std::move(value)));
        ANTHROPIC_TRY(committed, draft.commit_result(std::move(id), ItemKind::tool_call, std::move(call_id)));
        ANTHROPIC_STATUS(observations.add_result(std::move(committed)));
        tool_input.clear();
      } else if(kind == "thinking" || kind == "redacted_thinking") {
        if(kind == "thinking") ANTHROPIC_STATUS(anthropic_thinking(block));
        ANTHROPIC_TRY(committed, draft.commit_result(std::move(id), ItemKind::reasoning));
        ANTHROPIC_STATUS(observations.add_result(std::move(committed)));
      } else {
        ANTHROPIC_TRY(committed, draft.commit_result(std::move(id), ItemKind::message));
        ANTHROPIC_STATUS(observations.add_result(std::move(committed)));
      }
      transition<Phase::Event::Close>();
      return observations;
    }
    if(type == "message_delta") {
      ANTHROPIC_REQUIRE(phase.state() == Phase::State::BetweenBlocks && v.contains("delta"), "message delta before block stop");
      auto const& delta = v.at("delta");
      ANTHROPIC_STATUS(require_fields_result(delta, {"stop_reason", "stop_sequence"}));
      if(present(delta, "stop_reason")) {
        ANTHROPIC_TRY(raw, required_text(delta, "stop_reason"));
        ANTHROPIC_TRY(reason, anthropic_finish(raw, draft.has_tools()));
        ANTHROPIC_STATUS(draft.mark_result(reason));
      }
      if(auto it = v.find("usage"); it != v.end()) ANTHROPIC_STATUS(counters(*it));
      transition<Phase::Event::Metadata>();
      return ObservationBatchCore(Activity{});
    }
    if(type == "message_stop") {
      ANTHROPIC_REQUIRE(phase.state() == Phase::State::BetweenBlocks, "message stop before block stop");
      transition<Phase::Event::Stop>();
      return ObservationBatchCore(std::move(*this).finish(config));
    }
    return semantic_error("unsupported message event");
  }
  ir::Result<ir::ResponseRef> finish_result(EndpointConfig const& config) && {
    ANTHROPIC_REQUIRE(phase.state() == Phase::State::Stopped, "missing message stop");
    SemanticDraftCore replay(draft.message_id());
    for(std::size_t i = 0; i < blocks.size(); ++i) {
      auto result = read_anthropic_block(replay, blocks[i], i, false);
      if(auto* error = std::get_if<ir::Error>(&result)) return *error;
    }
    ANTHROPIC_TRY(matches, replay.matches_result(draft));
    ANTHROPIC_REQUIRE(matches, "messages replay semantics changed");
    ANTHROPIC_TRY(accounting, usage.finish_result());
    return std::move(draft).seal_result(config, {{"content", std::move(blocks)}}, std::move(accounting));
  }
  static ir::Result<ir::ResponseRef> decode_result(EndpointConfig const& config, ir::Json value, std::string id) {
    ANTHROPIC_REQUIRE(value.is_object() && value.contains("role") && value.at("role") == "assistant", "non-assistant response");
    ANTHROPIC_REQUIRE(value.contains("content") && value.at("content").is_array(), "invalid message content");
    AnthropicDecoder decoder(std::move(id));
    ANTHROPIC_STATUS(decoder.draft.identity_result(value));
    auto const& content = value.at("content");
    for(std::size_t i = 0; i < content.size(); ++i) {
      auto result = read_anthropic_block(decoder.draft, content[i], i);
      if(auto* error = std::get_if<ir::Error>(&result)) return *error;
    }
    ANTHROPIC_TRY(raw, required_text(value, "stop_reason"));
    ANTHROPIC_TRY(reason, anthropic_finish(raw, decoder.draft.has_tools()));
    ANTHROPIC_STATUS(decoder.draft.mark_result(reason));
    if(auto it = value.find("usage"); it != value.end()) ANTHROPIC_STATUS(decoder.counters(*it));
    ANTHROPIC_TRY(accounting, decoder.usage.finish_result());
    return std::move(decoder.draft).seal_result(config, {{"content", content}}, std::move(accounting));
  }

public:
  explicit AnthropicDecoder(std::string id) : draft(std::move(id)) {}
  ObservationBatchCore feed(EndpointConfig const& config, http::SseEvent const& event) {
    auto result = feed_result(config, event);
    if(auto* error = std::get_if<ir::Error>(&result)) return ir_protocol_failure(*error);
    return std::move(std::get<0>(result));
  }
  Observation finish(EndpointConfig const& config) && { return response_observation(std::move(*this).finish_result(config)); }
  static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
    if(present(value, "error") || (present(value, "type") && value.at("type") == "error")) return provider_failure(std::move(value));
    return response_observation(decode_result(config, std::move(value), std::move(id)));
  }
};
#undef ANTHROPIC_REQUIRE
#undef ANTHROPIC_STATUS
#undef ANTHROPIC_TRY
}
