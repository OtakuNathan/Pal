#pragma once
#include "codec_values.hpp"
#define SM_DEF "responses_item_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
#define RESP_REQUIRE(condition, diagnostic)                                                                                                                    \
  do {                                                                                                                                                         \
    if(!(condition)) return semantic_error(diagnostic);                                                                                                        \
  } while(false)
#define RESP_STATUS(expression)                                                                                                                                \
  do {                                                                                                                                                         \
    if(auto error = (expression)) return *error;                                                                                                               \
  } while(false)
#define RESP_TRY(name, expression)                                                                                                                             \
  auto name##_result = (expression);                                                                                                                           \
  if(auto* error = std::get_if<ir::Error>(&name##_result)) return *error;                                                                                      \
  auto name = std::move(std::get<0>(name##_result))

inline bool responses_evidence(ir::Json const& value, char const* name) {
  auto it = value.find(name);
  return it != value.end() && !it->is_null() && !it->empty();
}
inline ir::Result<std::string> response_block_text(ir::Json const& block, bool reasoning = false) {
  RESP_STATUS(require_fields_result(block, {"type", "text"}));
  RESP_REQUIRE(block.contains("type") && block.at("type") == (reasoning ? "summary_text" : "output_text"), "unsupported responses block");
  return required_text(block, "text");
}
inline ir::Status response_header(ir::Json const& item, bool active = false) {
  RESP_REQUIRE(item.is_object(), "invalid responses item");
  RESP_REQUIRE(!present(item, "id") || item.at("id").is_string(), "invalid output item id");
  if(present(item, "status")) {
    auto const& status = item.at("status");
    RESP_REQUIRE(status == "completed" || status == "incomplete" || (active && status == "in_progress"), "unsupported output item status");
  }
  return {};
}
// Validate the array in place; do not return a borrow of item storage.
inline ir::Status response_blocks(ir::Json const& item, bool reasoning, bool active = false) {
  RESP_STATUS(response_header(item, active));
  if(reasoning) {
    RESP_STATUS(require_fields_result(item, {"type", "id", "status", "summary", "encrypted_content"}));
    RESP_REQUIRE(item.contains("type") && item.at("type") == "reasoning", "invalid reasoning item");
    RESP_REQUIRE(!present(item, "encrypted_content") || item.at("encrypted_content").is_string(), "invalid encrypted reasoning");
    if(!present(item, "summary")) return {};
  } else {
    RESP_STATUS(require_fields_result(item, {"type", "id", "role", "status", "content"}));
    RESP_REQUIRE(item.contains("type") && item.at("type") == "message" && (!present(item, "role") || item.at("role") == "assistant"),
                 "unsupported responses message");
  }
  const char* key = reasoning ? "summary" : "content";
  RESP_REQUIRE(item.contains(key) && item.at(key).is_array(), "invalid responses content");
  return {};
}
inline ir::Status response_call_header(ir::Json const& item, bool active = false) {
  RESP_STATUS(response_header(item, active));
  RESP_STATUS(require_fields_result(item, {"type", "id", "status", "call_id", "name", "arguments"}));
  RESP_TRY(id, required_text(item, "call_id"));
  RESP_TRY(name, required_text(item, "name"));
  RESP_REQUIRE(item.contains("type") && item.at("type") == "function_call" && !blank(id) && !blank(name), "invalid responses call");
  RESP_REQUIRE(!present(item, "arguments") || item.at("arguments").is_string() || item.at("arguments").is_object(),
               "invalid responses argument representation");
  return {};
}
inline ir::Result<ir::ToolCall> response_call(ir::Json const& item) {
  RESP_STATUS(response_call_header(item));
  ir::Json args = ir::Json::object();
  if(present(item, "arguments")) {
    RESP_TRY(decoded, decode_arguments_result(item.at("arguments")));
    args = std::move(decoded);
  }
  return typed_call_result(item.at("call_id").get<std::string>(), item.at("name").get<std::string>(), std::move(args));
}
inline ir::Result<std::string> response_item_id(SemanticDraftCore const& draft, ir::Json const& item, std::size_t index) {
  RESP_TRY(type, required_text(item, "type"));
  RESP_REQUIRE(!present(item, "id") || item.at("id").is_string(), "invalid output item id");
  if(type == "function_call" && (!present(item, "id") || item.at("id").get_ref<std::string const&>().empty())) return required_text(item, "call_id");
  return item_identity_result(draft, item, index);
}
inline ir::Result<ObservationBatchCore> read_response_item(SemanticDraftCore& draft, ir::Json const& item, std::size_t index, bool commit = true,
                                                           bool open = false) {
  RESP_TRY(type, required_text(item, "type"));
  ObservationBatchCore observations;
  ItemKind kind;
  std::optional<std::string> call_id;
  if(type == "function_call") {
    RESP_STATUS(response_call_header(item, open));
    kind = ItemKind::tool_call;
    if(!open) {
      RESP_TRY(call, response_call(item));
      call_id = call.call_id;
      RESP_TRY(value, draft.call_result(std::move(call)));
      RESP_STATUS(observations.add_result(std::move(value)));
    }
  } else if(type == "message" || type == "reasoning") {
    bool reasoning = type == "reasoning";
    kind = reasoning ? ItemKind::reasoning : ItemKind::message;
    RESP_STATUS(response_blocks(item, reasoning, open));
    auto key = reasoning ? "summary" : "content";
    if(present(item, key))
      for(auto const& block : item.at(key)) {
        RESP_TRY(text, response_block_text(block, reasoning));
        RESP_TRY(value, reasoning ? draft.reason_result(std::move(text)) : draft.append_result(std::move(text)));
        RESP_STATUS(observations.add_result(std::move(value)));
      }
  } else return semantic_error("unsupported responses output item");
  if(commit) {
    RESP_TRY(id, response_item_id(draft, item, index));
    RESP_TRY(value, draft.commit_result(std::move(id), kind, std::move(call_id)));
    RESP_STATUS(observations.add_result(std::move(value)));
  }
  return observations;
}
inline ir::Result<bool> same_response_content(ir::Json const& left, ir::Json const& right, bool active = false) {
  RESP_TRY(kind, required_text(left, "type"));
  RESP_TRY(right_kind, required_text(right, "type"));
  if(kind != right_kind) return false;
  if(kind == "function_call") {
    RESP_STATUS(response_call_header(left, active));
    RESP_TRY(call, response_call(right));
    if(left.at("call_id") != call.call_id || left.at("name") != call.name) return false;
    if(active && (!present(left, "arguments") || left.at("arguments").empty())) return true;
    if(!present(left, "arguments")) return call.arguments.empty();
    if(left.at("arguments").is_string() && present(right, "arguments") && right.at("arguments").is_string())
      return left.at("arguments") == right.at("arguments");
    RESP_TRY(args, decode_arguments_result(left.at("arguments")));
    return equivalent_json(args, call.arguments);
  }
  bool reasoning = kind == "reasoning";
  RESP_STATUS(response_blocks(left, reasoning, active));
  RESP_STATUS(response_blocks(right, reasoning));
  const char* key = reasoning ? "summary" : "content";
  auto n = present(left, key) ? left.at(key).size() : 0, m = present(right, key) ? right.at(key).size() : 0;
  if(n != m) return false;
  for(std::size_t i = 0; i < n; ++i) {
    RESP_TRY(a, response_block_text(left.at(key)[i], reasoning));
    RESP_TRY(b, response_block_text(right.at(key)[i], reasoning));
    if(a != b) return false;
  }
  if(reasoning && responses_evidence(left, "encrypted_content") &&
     (!present(right, "encrypted_content") || left.at("encrypted_content") != right.at("encrypted_content")))
    return false;
  return true;
}
struct ResponsesItemMachine final : jacquard::ResponsesItemPhase::Machine<ResponsesItemMachine> {
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, ResponsesItemMachine&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(ResponsesItemMachine::validate_rulebook());

class ResponsesDecoder final {
  using Phase = ResponsesItemMachine;
  Phase phase;
  SemanticDraftCore draft;
  StreamUsageCore usage{false};
  ir::Json items = ir::Json::array();
  std::optional<ir::Json> active;
  std::optional<std::int64_t> sequence;
  template <Phase::Event E> void transition() noexcept {
    if(!phase.dispatch<E>()) {
      std::fputs("native responses item phase invariant\n", stderr);
      std::terminate();
    }
  }
  bool item_open() const noexcept {
    auto s = phase.state();
    return s == Phase::State::ItemOpen || s == Phase::State::BlockOpen || s == Phase::State::BlockTextDone || s == Phase::State::ArgumentsDone;
  }
  ir::Status observe(ir::Json const& value) {
    RESP_STATUS(draft.identity_result(value));
    RESP_REQUIRE(!responses_evidence(value, "input_transformations") && (!present(value, "reasoning") || !responses_evidence(value.at("reasoning"), "context")),
                 "responses context evidence not supported");
    auto it = value.find("usage");
    if(it == value.end() || it->is_null()) return {};
    auto const& v = *it;
    RESP_STATUS(require_fields_result(v, {"input_tokens", "output_tokens", "total_tokens", "input_tokens_details", "output_tokens_details"}));
    RESP_STATUS(usage.input_result(v, "input_tokens"));
    RESP_STATUS(usage.output_result(v, "output_tokens"));
    if(present(v, "input_tokens_details")) {
      auto const& details = v.at("input_tokens_details");
      RESP_STATUS(require_fields_result(details, {"cached_tokens"}));
      RESP_STATUS(usage.cached_result(details, "cached_tokens", "input_tokens_details.cached_tokens"));
    }
    if(present(v, "output_tokens_details")) {
      auto const& details = v.at("output_tokens_details");
      RESP_STATUS(require_fields_result(details, {"reasoning_tokens"}));
      RESP_STATUS(usage.reasoning_result(details, "reasoning_tokens", "output_tokens_details.reasoning_tokens"));
    }
    return {};
  }
  ir::Status index_check(ir::Json const& event) const {
    RESP_TRY(index, required_counter(event, "output_index"));
    RESP_REQUIRE(item_open() && active && std::uint64_t(index) == items.size(), "responses event outside active item");
    RESP_REQUIRE(!present(event, "item_id") || (present(*active, "id") && event.at("item_id") == active->at("id")), "responses event item identity mismatch");
    return {};
  }
  ir::Status block_check(ir::Json const& event, bool reasoning) const {
    RESP_STATUS(index_check(event));
    auto s = phase.state();
    RESP_REQUIRE(s == Phase::State::BlockOpen || s == Phase::State::BlockTextDone, "responses event outside active block");
    RESP_REQUIRE(active->at("type") == (reasoning ? "reasoning" : "message"), "responses event outside active block");
    auto const& array = active->at(reasoning ? "summary" : "content");
    RESP_TRY(index, required_counter(event, reasoning ? "summary_index" : "content_index"));
    RESP_REQUIRE(!array.empty() && std::uint64_t(index) == array.size() - 1, "responses event outside active block");
    return {};
  }
  ir::Result<ir::ResponseRef> settle(EndpointConfig const& config, ir::Json const& response, ir::Finish finish) {
    RESP_STATUS(observe(response));
    RESP_REQUIRE(!item_open() && !active && (phase.state() == Phase::State::Waiting || phase.state() == Phase::State::BetweenItems),
                 "responses terminal with unclosed item");
    if(present(response, "output")) {
      auto const& final = response.at("output");
      RESP_REQUIRE(final.is_array(), "invalid responses output");
      if(items.empty()) {
        for(auto const& item : final) {
          RESP_TRY(read, read_response_item(draft, item, items.size()));
          (void)read;
          items.push_back(item);
        }
      } else {
        RESP_REQUIRE(final.size() == items.size(), "responses terminal output count mismatch");
        for(std::size_t i = 0; i < items.size(); ++i) {
          RESP_TRY(a, response_item_id(draft, items[i], i));
          RESP_TRY(b, response_item_id(draft, final[i], i));
          RESP_REQUIRE(a == b, "responses item identity changed");
          RESP_TRY(same, same_response_content(items[i], final[i]));
          RESP_REQUIRE(same, "responses final item content mismatch");
        }
        items = final;
      }
    }
    if(finish == ir::Finish::stop)
      for(auto const& item : items)
        RESP_REQUIRE(!present(item, "status") || item.at("status") == "completed", "incomplete response item in successful terminal");
    if(finish == ir::Finish::stop && draft.has_tools()) finish = ir::Finish::tool_calls;
    RESP_STATUS(draft.mark_result(finish));
    RESP_TRY(accounting, usage.finish_result());
    auto result = std::move(draft).seal_result(config, {{"output", std::move(items)}}, std::move(accounting));
    if(std::holds_alternative<ir::ResponseRef>(result)) transition<Phase::Event::Settle>();
    return result;
  }
  ir::Result<ObservationBatchCore> feed_result(EndpointConfig const& config, http::SseEvent const& frame) {
    RESP_REQUIRE(frame.data != "[DONE]", "responses stream lacks semantic terminal");
    RESP_TRY(value, ir::parse_json(frame.data));
    RESP_REQUIRE(value.is_object(), "invalid responses event");
    if(present(value, "sequence_number")) {
      RESP_TRY(next, required_counter(value, "sequence_number"));
      RESP_REQUIRE(!sequence || next > *sequence, "repeated responses event sequence");
      sequence = next;
    }
    if(!present(value, "type")) {
      if(present(value, "error") || (present(value, "status") && value.at("status") == "failed"))
        return ObservationBatchCore(provider_failure(std::move(value)));
      RESP_TRY(status, required_text(value, "status"));
      RESP_REQUIRE(status == "completed" || status == "incomplete", "unsupported responses terminal status");
      RESP_REQUIRE(status != "completed" || !responses_evidence(value, "incomplete_details"), "contradictory response status");
      return ObservationBatchCore(response_observation(settle(config, value, status == "completed" ? ir::Finish::stop : ir::Finish::length)));
    }
    RESP_TRY(type, required_text(value, "type"));
    RESP_STATUS(event_identity_result(frame, type));
    if(type == "error" || type == "response.failed") return ObservationBatchCore(provider_failure(std::move(value)));
    if(type == "response.created" || type == "response.in_progress") {
      RESP_REQUIRE(value.contains("response") && (type != "response.created" || phase.state() == Phase::State::Waiting) &&
                       phase.state() != Phase::State::Settled,
                   "invalid response start");
      auto const& response = value.at("response");
      RESP_STATUS(observe(response));
      RESP_REQUIRE(!responses_evidence(response, "output") && (!present(response, "status") || response.at("status") == "in_progress"),
                   "unsupported response start");
      if(type == "response.created") transition<Phase::Event::Start>();
      else transition<Phase::Event::Progress>();
      return ObservationBatchCore(Activity{});
    }
    if(type == "response.completed" || type == "response.incomplete") {
      RESP_REQUIRE(value.contains("response") && value.at("response").is_object(), "missing responses terminal");
      auto const& response = value.at("response");
      auto status = type == "response.completed" ? "completed" : "incomplete";
      if(present(response, "error")) return ObservationBatchCore(provider_failure(std::move(value)));
      RESP_REQUIRE(!present(response, "status") || response.at("status") == status, "responses terminal status mismatch");
      RESP_REQUIRE(type != "response.completed" || !responses_evidence(response, "incomplete_details"), "contradictory response status");
      return ObservationBatchCore(response_observation(settle(config, response, type == "response.completed" ? ir::Finish::stop : ir::Finish::length)));
    }
    RESP_REQUIRE(phase.state() != Phase::State::Waiting && phase.state() != Phase::State::Settled, "responses item event outside active response");
    if(type == "response.output_item.added") {
      RESP_TRY(index, required_counter(value, "output_index"));
      RESP_REQUIRE(phase.state() == Phase::State::BetweenItems && !active && std::uint64_t(index) == items.size() && value.contains("item"),
                   "invalid responses item start");
      auto const& item = value.at("item");
      RESP_TRY(observed, read_response_item(draft, item, items.size(), false, true));
      active = item;
      transition<Phase::Event::OpenItem>();
      return observed;
    }
    if(type == "response.content_part.added" || type == "response.reasoning_summary_part.added") {
      RESP_STATUS(index_check(value));
      bool reasoning = type == "response.reasoning_summary_part.added";
      RESP_REQUIRE(phase.state() == Phase::State::ItemOpen && active->at("type") == (reasoning ? "reasoning" : "message"), "responses block type mismatch");
      RESP_TRY(index, required_counter(value, reasoning ? "summary_index" : "content_index"));
      auto& content = (*active)[reasoning ? "summary" : "content"];
      if(content.is_null()) content = ir::Json::array();
      RESP_REQUIRE(std::uint64_t(index) == content.size() && value.contains("part"), "invalid responses block start");
      auto const& part = value.at("part");
      RESP_TRY(text, response_block_text(part, reasoning));
      RESP_TRY(observed, reasoning ? draft.reason_result(std::move(text)) : draft.append_result(std::move(text)));
      content.push_back(part);
      transition<Phase::Event::OpenBlock>();
      return ObservationBatchCore(std::move(observed));
    }
    if(type == "response.output_text.delta" || type == "response.reasoning_summary_text.delta") {
      bool reasoning = type == "response.reasoning_summary_text.delta";
      RESP_STATUS(block_check(value, reasoning));
      RESP_REQUIRE(phase.state() == Phase::State::BlockOpen, "responses text after block finish");
      RESP_TRY(delta, required_text(value, "delta"));
      auto& part = (*active)[reasoning ? "summary" : "content"].back();
      part.at("text").get_ref<std::string&>() += delta;
      RESP_TRY(observed, reasoning ? draft.reason_result(std::move(delta)) : draft.append_result(std::move(delta)));
      transition<Phase::Event::TextDelta>();
      return ObservationBatchCore(std::move(observed));
    }
    if(type == "response.output_text.done" || type == "response.reasoning_summary_text.done") {
      bool reasoning = type == "response.reasoning_summary_text.done";
      RESP_STATUS(block_check(value, reasoning));
      RESP_REQUIRE(phase.state() == Phase::State::BlockOpen, "responses repeated block finish");
      RESP_TRY(expected, response_block_text(active->at(reasoning ? "summary" : "content").back(), reasoning));
      RESP_TRY(text, required_text(value, "text"));
      RESP_REQUIRE(expected == text, "responses final block text mismatch");
      transition<Phase::Event::TextDone>();
      return ObservationBatchCore(Activity{});
    }
    if(type == "response.content_part.done" || type == "response.reasoning_summary_part.done") {
      bool reasoning = type == "response.reasoning_summary_part.done";
      RESP_STATUS(block_check(value, reasoning));
      RESP_REQUIRE(value.contains("part"), "missing responses final block");
      auto& part = (*active)[reasoning ? "summary" : "content"].back();
      auto const& final = value.at("part");
      RESP_TRY(a, response_block_text(part, reasoning));
      RESP_TRY(b, response_block_text(final, reasoning));
      RESP_REQUIRE(a == b, "responses block content mismatch");
      part = final;
      transition<Phase::Event::CloseBlock>();
      return ObservationBatchCore(Activity{});
    }
    if(type == "response.function_call_arguments.delta" || type == "response.function_call_arguments.done") {
      RESP_STATUS(index_check(value));
      RESP_REQUIRE(phase.state() == Phase::State::ItemOpen && active->at("type") == "function_call", "responses tool arguments outside active call");
      auto& raw = (*active)["arguments"];
      if(raw.is_null()) raw = "";
      RESP_REQUIRE(raw.is_string(), "mixed responses argument representations");
      auto& text = raw.get_ref<std::string&>();
      if(type == "response.function_call_arguments.delta") {
        RESP_TRY(delta, required_text(value, "delta"));
        text += delta;
        transition<Phase::Event::ArgumentDelta>();
      } else {
        RESP_TRY(final, required_text(value, "arguments"));
        RESP_REQUIRE(text.empty() || text == final, "responses argument final mismatch");
        text = std::move(final);
        transition<Phase::Event::ArgumentDone>();
      }
      return ObservationBatchCore(Activity{});
    }
    if(type == "response.output_item.done") {
      RESP_STATUS(index_check(value));
      RESP_REQUIRE((phase.state() == Phase::State::ItemOpen || phase.state() == Phase::State::ArgumentsDone) && value.contains("item"),
                   "responses item closed before block");
      auto const& final = value.at("item");
      RESP_TRY(a, response_item_id(draft, *active, items.size()));
      RESP_TRY(id, response_item_id(draft, final, items.size()));
      RESP_REQUIRE(a == id, "responses item identity changed");
      RESP_REQUIRE(phase.state() != Phase::State::ArgumentsDone || (present(final, "arguments") && active->at("arguments") == final.at("arguments")),
                   "responses completed arguments changed");
      RESP_TRY(same, same_response_content(*active, final, true));
      RESP_REQUIRE(same, "responses item content mismatch");
      ObservationBatchCore observations;
      RESP_TRY(kind, required_text(final, "type"));
      if(kind == "function_call") {
        RESP_TRY(call, response_call(final));
        auto call_id = call.call_id;
        RESP_TRY(observed, draft.call_result(std::move(call)));
        RESP_STATUS(observations.add_result(std::move(observed)));
        RESP_TRY(committed, draft.commit_result(std::move(id), ItemKind::tool_call, std::move(call_id)));
        RESP_STATUS(observations.add_result(std::move(committed)));
      } else {
        RESP_TRY(committed, draft.commit_result(std::move(id), kind == "reasoning" ? ItemKind::reasoning : ItemKind::message));
        RESP_STATUS(observations.add_result(std::move(committed)));
      }
      items.push_back(final);
      active.reset();
      transition<Phase::Event::CloseItem>();
      return observations;
    }
    return semantic_error("unsupported responses event");
  }
  static ir::Result<ir::ResponseRef> decode_result(EndpointConfig const& config, ir::Json value, std::string id) {
    RESP_TRY(status, required_text(value, "status"));
    RESP_REQUIRE(status == "completed" || status == "incomplete", "unsupported responses terminal status");
    RESP_REQUIRE(status != "completed" || !responses_evidence(value, "incomplete_details"), "contradictory response status");
    ResponsesDecoder decoder(std::move(id));
    return decoder.settle(config, value, status == "completed" ? ir::Finish::stop : ir::Finish::length);
  }

public:
  explicit ResponsesDecoder(std::string id) : draft(std::move(id)) {}
  ObservationBatchCore feed(EndpointConfig const& config, http::SseEvent const& frame) {
    auto result = feed_result(config, frame);
    if(auto* error = std::get_if<ir::Error>(&result)) return ir_protocol_failure(*error);
    return std::move(std::get<0>(result));
  }
  Observation finish(EndpointConfig const&) && { return ir_protocol_failure(semantic_error("responses stream missing semantic terminal")); }
  static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
    if(present(value, "error") || (present(value, "status") && value.at("status") == "failed")) return provider_failure(std::move(value));
    return response_observation(decode_result(config, std::move(value), std::move(id)));
  }
};
#undef RESP_REQUIRE
#undef RESP_STATUS
#undef RESP_TRY
}
