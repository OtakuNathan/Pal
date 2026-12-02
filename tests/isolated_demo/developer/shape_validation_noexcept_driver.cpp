#include "shape_validation.hpp"
#include "json_exchange.hpp"
#include "semantic_draft.hpp"
#include "completion_decoder.hpp"
#include "anthropic_decoder.hpp"
#include "responses_decoder.hpp"
#include "gemini_decoder.hpp"
#include "frozen_projection.hpp"
#include <type_traits>
#include <cstdlib>
#include <chrono>
#include <cstdio>
namespace m = pal::native_v1::model;
namespace s = m::shapes;
namespace ir = pal::native_v1::ir;
namespace http = pal::native_v1::http;
void check(bool ok) {
  if(!ok) std::abort();
}
struct Io final : m::HttpIo {
  std::optional<http::ReceiverPin> pending;
  unsigned refusals = 0, cancels = 0;
  http::Admission submit(http::Request) noexcept override { return http::RequestId{1}; }
  http::NextAdmission next(http::RequestId id, http::ReceiverPin pin) noexcept override {
    check(id.value == 1 && bool(pin) && !pending);
    if(refusals) {
      --refusals;
      return http::NextAdmission::busy;
    }
    pending.emplace(std::move(pin));
    return http::NextAdmission::queued;
  }
  bool cancel(http::RequestId id) noexcept override {
    check(id.value == 1);
    ++cancels;
    return true;
  }
  void emit(http::Observation value) {
    check(pending.has_value());
    auto pin = std::move(*pending);
    pending.reset();
    std::move(pin).resume(std::move(value));
  }
};
m::CountResult decode(ir::Json value) noexcept { return s::decode_count_value(std::move(value), "input_tokens"); }
struct Settlement {
  std::optional<m::CountResult> result;
  s::JoinState state = s::JoinState::unresolved;
};
auto exchange(std::shared_ptr<Io> io, std::shared_ptr<Settlement> settled) {
  auto complete = [settled](m::CountResult value, s::JoinState state) noexcept {
    check(!settled->result);
    settled->result.emplace(std::move(value));
    settled->state = state;
  };
  return std::make_shared<s::JsonExchange<m::CountResult, decode, decltype(complete)>>(std::move(io), std::move(complete));
}
namespace rw = s::responses_wire;
void responses_parser_contract() {
  auto parse = [](std::string_view v) { return rw::parse(v); };
  // The tag may appear last, keys can be escaped, and envelope extensions
  // remain admitted without affecting the generated required-field rules.
  auto value = parse(
      R"({"delta":"hi \uD83C\uDF31","item_id":"m","output_index":0,"content_index":1,"extension":{"list":[null,1,{"x":true}]},"sequence_number":17,"t\u0079pe":"response.output_text.delta"})");
  auto* event = std::get_if<rw::Event>(&value);
  check(event && event->kind == rw::Kind::text_delta && event->name == "response.output_text.delta" && event->sequence == 17 && event->item_id == "m" &&
        event->output == 0 && event->content == 1 && event->delta == "hi 🌱");
  for(auto invalid : {R"({"type":"response.output_text.delta","output_index":0,"content_index":0})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":null})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":{}})",
                      R"({"type":"response.output_text.delta","output_index":-1,"content_index":0,"delta":"hi"})",
                      R"({"type":"response.output_text.delta","output_index":0.0,"content_index":0,"delta":"hi"})",
                      R"({"type":"response.output_text.delta","output_index":9223372036854775808,"content_index":0,"delta":"hi"})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","item_id":{}})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","sequence_number":false})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","d\u0065lta":"dup"})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","extension":[{"x":1,"x":2}]})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"\uD800"})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi"} {})",
                      R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi","unknown":1,"unknown":2})",
                      R"({"type":"response.output_text.delta.extra","output_index":0,"content_index":0,"delta":"hi"})",
                      R"({"type":"response.output_item.added","output_index":0,"item":[]})", R"({"type":"response.created","response":null})", R"([])",
                      R"(null)", R"({"type":42})"})
    check(std::holds_alternative<ir::Error>(parse(invalid)));
  std::string nul = R"({"type":"error"})";
  nul.push_back('\0');
  check(std::holds_alternative<ir::Error>(parse(nul)));
  std::string deep = R"({"type":"error","extra":)";
  deep.append(128, '[');
  deep += "null";
  deep.append(128, ']');
  deep += '}';
  auto depth = parse(deep);
  check(std::holds_alternative<ir::Error>(depth) && std::get<ir::Error>(depth).kind == ir::ErrorKind::limit);
  auto complex = parse(R"({"item":{"id":"x","type":"function_call","arguments":{"q":[1,2]}},"output_index":0,"type":"response.output_item.added"})");
  auto* item = std::get_if<rw::Event>(&complex);
  check(item && item->kind == rw::Kind::item_added && item->payload.at("arguments").at("q").at(1) == 2);
}
int responses_parser_benchmark() {
  constexpr std::array<std::string_view, 3> samples{
      R"({"type":"response.output_text.delta","item_id":"msg_1234567890","output_index":0,"content_index":0,"sequence_number":13,"delta":"hello","logprobs":[]})",
      R"({"type":"response.reasoning_summary_text.delta","output_index":0,"summary_index":1,"item_id":"rs_1234","sequence_number":14,"delta":"think more"})",
      R"({"type":"response.function_call_arguments.delta","output_index":1,"item_id":"fc_1234","sequence_number":15,"delta":"{\"query\":\"hello\"}"})"};
  constexpr std::size_t iterations = 150'000;
  auto measure = [&](bool typed) {
    std::size_t bytes = 0;
    auto start = std::chrono::steady_clock::now();
    for(std::size_t i = 0; i < iterations; ++i) {
      auto wire = samples[i % samples.size()];
      if(typed) {
        auto result = rw::parse(wire);
        auto* event = std::get_if<rw::Event>(&result);
        check(event);
        bytes += event->delta.size() + static_cast<std::size_t>(event->output) + event->name.size();
      } else {
        auto result = ir::parse_json(wire);
        auto* event = std::get_if<ir::Json>(&result);
        check(event);
        auto type = event->at("type").get<std::string>();
        auto delta = event->at("delta").get<std::string>();
        bytes += delta.size() + std::get<0>(s::required_counter(*event, "output_index")) + type.size();
      }
    }
    auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return std::pair{elapsed, bytes};
  };
  // Alternate order to reduce warm-up/order bias. Keep an observable checksum.
  for(int i = 0; i < 5; ++i) {
    auto a = measure(i % 2 != 0), b = measure(i % 2 == 0);
    check(a.second == b.second);
    std::printf("dom_ms=%.3f typed_ms=%.3f checksum=%zu\n", i % 2 ? b.first : a.first, i % 2 ? a.first : b.first, a.second);
  }
  return 0;
}
int main(int argc, char** argv) {
  if(argc == 2 && std::string_view(argv[1]) == "--benchmark-responses-parser") return responses_parser_benchmark();
  responses_parser_contract();
  m::EndpointConfig config{"endpoint", "model", "http://example.invalid", {"openai_completion"}, {}, ir::Json::object()};
  static_assert(!std::is_copy_constructible_v<s::SemanticDraftCore> && !std::is_move_constructible_v<s::SemanticDraftCore>);
  {
    s::SemanticDraftCore draft("assistant");
    check(!draft.identity_result({{"id", "generation"}}));
    check(draft.identity_result({{"model", "m"}, {"service_tier", 17}}).has_value());
    check(draft.generation_id() == "generation");
    check(!draft.identity_result({{"model", "different"}})); // no partial publication
    check(draft.identity_result({{"id", "different"}}).has_value());
    check(std::holds_alternative<m::Observation>(draft.append_result("hello")));
    ir::ToolCall tool{"call", "test", ir::Json::object()};
    check(std::holds_alternative<m::ToolDelta>(draft.call_result(tool)));
    check(std::holds_alternative<ir::Error>(draft.call_result(tool)));
    check(std::holds_alternative<ir::Error>(draft.commit_result("unknown", m::ItemKind::tool_call, "missing")));
    check(std::holds_alternative<m::ItemCommitted>(draft.commit_result("item", m::ItemKind::tool_call, "call")));
    check(std::holds_alternative<ir::Error>(draft.commit_result("item", m::ItemKind::tool_call, "call")));
    check(!draft.mark_result(ir::Finish::tool_calls));
    check(!draft.mark_result(ir::Finish::tool_calls));
    check(draft.mark_result(ir::Finish::stop).has_value());
    check(std::holds_alternative<ir::Error>(draft.append_result("after")));
    check(std::holds_alternative<ir::Error>(draft.call_result({"another", "test", ir::Json::object()})));
    auto result = std::move(draft).seal_result(config, ir::Json::object(), {});
    auto* value = std::get_if<ir::ResponseRef>(&result);
    check(value && (*value)->finish_reason == ir::Finish::tool_calls && (*value)->message.parts.size() == 2);
    check((*value)->provider_generation_id == "generation" && (*value)->returned_model == "different");
    check(draft.identity_result({{"id", "generation"}}).has_value());
    check(draft.mark_result(ir::Finish::tool_calls).has_value());
    check(std::holds_alternative<ir::Error>(draft.commit_result("late", m::ItemKind::message)));
    check(std::holds_alternative<ir::Error>(std::move(draft).seal_result(config, ir::Json::object(), {})));
  }
  {
    s::SemanticDraftCore draft("empty");
    check(!draft.mark_result(ir::Finish::length));
    auto result = std::move(draft).seal_empty_length_result(config, ir::Json::array(), {});
    auto* value = std::get_if<ir::ResponseRef>(&result);
    check(value && (*value)->finish_reason == ir::Finish::length && (*value)->message.parts.empty() && !(*value)->message.replay);
  }
  {
    s::SemanticDraftCore draft("early");
    check(std::holds_alternative<m::Observation>(draft.append_result("partial")));
    check(std::holds_alternative<ir::Error>(std::move(draft).seal_result(config, ir::Json::object(), {})));
    check(draft.mark_result(ir::Finish::stop).has_value()); // Refused cannot reopen
  }
  {
    s::SemanticDraftCore draft("contradiction");
    check(std::holds_alternative<m::ToolDelta>(draft.call_result({"call", "test", ir::Json::object()})));
    check(!draft.mark_result(ir::Finish::stop));
    check(std::holds_alternative<ir::Error>(std::move(draft).seal_result(config, ir::Json::object(), {})));
  }
  // Actual Completion decoder, compiled with exceptions disabled. Its JSON
  // values are admitted only through the guarded parser/field contracts.
  auto parse = [](std::string_view wire) {
    auto result = ir::parse_json(wire);
    check(std::holds_alternative<ir::Json>(result));
    return std::move(std::get<0>(result));
  };
  auto protocol = [](m::Observation const& result) {
    auto* f = std::get_if<m::Failure>(&result);
    return f && f->kind == m::FailureKind::protocol && f->ir_error.has_value();
  };
  auto frame = [](std::string wire) { return http::SseEvent{"message", {}, std::move(wire), {}}; };
  {
    s::CompletionDecoder decoder("assistant");
    auto first = decoder.feed(config, frame(R"({"id":"g","choices":[{"index":0,"delta":{"role":"assistant","content":"hel"}}]})"));
    check(std::get<m::TextDelta>(first.first).text == "hel");
    auto last =
        decoder.feed(config, frame(R"({"choices":[{"delta":{"content":"lo"},"finish_reason":"stop"}],"usage":{"prompt_tokens":12,"completion_tokens":3}})"));
    check(std::get<m::TextDelta>(last.first).text == "lo");
    auto end = decoder.feed(config, frame("[DONE]"));
    auto* done = std::get_if<m::Completed>(&end.first);
    check(done && std::get<ir::Text>(done->response->message.parts[0]).text == "hello" && done->response->usage.input_tokens == 12);
  }
  {
    auto result = s::CompletionDecoder::decode(
        config,
        parse(
            R"({"id":"g","choices":[{"message":{"role":"assistant","tool_calls":[{"id":"c","function":{"name":"run","arguments":"{\"x\": 1}"}}]},"finish_reason":"tool_calls"}]})"),
        "assistant");
    auto* done = std::get_if<m::Completed>(&result);
    check(done && done->response->finish_reason == ir::Finish::tool_calls);
    check(std::get<ir::ToolCall>(done->response->message.parts[0]).arguments["x"] == 1);
  }
  for(auto bad :
      {R"(null)", R"([])", R"({})", R"({"choices":null})", R"({"choices":[null]})", R"({"choices":[{"message":null,"finish_reason":"stop"}]})",
       R"({"choices":[{"message":{"role":"assistant","content":7},"finish_reason":"stop"}]})",
       R"({"choices":[{"message":{"role":"assistant","content":[{"type":"text","text":null}]},"finish_reason":"stop"}]})",
       R"({"choices":[{"message":{"role":"assistant","tool_calls":[{"id":"c","function":null}]},"finish_reason":"tool_calls"}]})",
       R"({"choices":[{"message":{"role":"assistant","tool_calls":[{"id":"c","function":{"name":"run","arguments":"["}}]},"finish_reason":"tool_calls"}]})",
       R"({"choices":[{"message":{"role":"assistant","content":"ok"},"finish_reason":7}]})",
       R"({"choices":[{"message":{"role":"assistant","content":"ok"},"finish_reason":"stop"}],"usage":{"prompt_tokens":-1}})"})
    check(protocol(s::CompletionDecoder::decode(config, parse(bad), "assistant")));
  for(auto bad :
      {R"(null)", R"({"choices":false})", R"({"choices":[null]})", R"({"choices":[{"delta":{"role":"assistant","content":5}}]})",
       R"({"choices":[{"delta":{"tool_calls":[{"index":"0"}]}}]})", R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"name":false}}]}}]})",
       R"({"choices":[{"delta":{"tool_calls":[{"id":"c","index":0,"function":{"arguments":7}}]}}]})", R"({"choices":[{"delta":{},"finish_reason":false}]})",
       R"({"choices":[],"usage":{"prompt_tokens":"bad"}})"}) {
    s::CompletionDecoder decoder("assistant");
    check(protocol(decoder.feed(config, frame(bad)).first));
  }
  {
    s::CompletionDecoder decoder("assistant");
    decoder.feed(config, frame(R"({"choices":[{"delta":{"content":"hello"},"finish_reason":"stop"}]})"));
    check(protocol(decoder.feed(config, frame(R"({"choices":[{"delta":{"content":"late"}}]})")).first));
  }
  {
    auto config2 = config;
    config2.shape = ir::ShapeId{"anthropic_messages"};
    auto start = R"({"type":"message_start","message":{"role":"assistant","content":[],"id":"g","usage":{"input_tokens":5}}})";
    s::AnthropicDecoder decoder("assistant");
    check(std::holds_alternative<m::Activity>(decoder.feed(config2, frame(start)).first));
    check(std::holds_alternative<m::Activity>(
        decoder.feed(config2, frame(R"({"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}})")).first));
    auto delta = decoder.feed(config2, frame(R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"hello"}})"));
    check(std::get<m::TextDelta>(delta.first).text == "hello");
    auto closed = decoder.feed(config2, frame(R"({"type":"content_block_stop","index":0})"));
    check(std::holds_alternative<m::ItemCommitted>(closed.first));
    check(std::holds_alternative<m::Activity>(
        decoder.feed(config2, frame(R"({"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":2}})")).first));
    auto result = decoder.feed(config2, frame(R"({"type":"message_stop"})"));
    auto* done = std::get_if<m::Completed>(&result.first);
    check(done && std::get<ir::Text>(done->response->message.parts[0]).text == "hello" && done->response->usage.input_tokens == 5);
    for(auto bad : {R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"early"}})", R"({"type":"message_start","message":null})",
                    R"({"type":7})", R"({"type":"message_stop"})"}) {
      s::AnthropicDecoder invalid("assistant");
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    for(auto bad : {R"({"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}})",
                    R"({"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":"","signature":5}})",
                    R"({"type":"content_block_start","index":0,"content_block":{"type":"redacted_thinking","data":[]}})",
                    R"({"type":"content_block_start","index":0,"content_block":{"type":"tool_use","id":"a","name":"f","input":7}})",
                    R"({"type":"message_start","message":{"role":"assistant","content":[]}})"}) {
      s::AnthropicDecoder invalid("assistant");
      invalid.feed(config2, frame(start));
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    for(auto bad : {R"({"type":"content_block_delta","index":1,"delta":{"type":"thinking_delta","thinking":"bad"}})",
                    R"({"type":"content_block_delta","index":0,"delta":{"type":"signature_delta","signature":null}})",
                    R"({"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"bad"}})", R"({"type":"content_block_stop","index":0})",
                    R"({"type":"message_stop"})"}) {
      s::AnthropicDecoder invalid("assistant");
      invalid.feed(config2, frame(start));
      invalid.feed(config2, frame(R"({"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":""}})"));
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    for(auto bad : {R"(null)", R"({"role":"assistant","content":null})",
                    R"({"role":"assistant","content":[{"type":"thinking","thinking":"ok"}],"stop_reason":"end_turn"})",
                    R"({"role":"assistant","content":[{"type":"tool_use","id":"c","name":"f","input":[]}],"stop_reason":"tool_use"})"})
      check(protocol(s::AnthropicDecoder::decode(config2, parse(bad), "assistant")));
  }
  {
    auto config2 = config;
    config2.shape = ir::ShapeId{"openai_response"};
    auto created = R"({"type":"response.created","sequence_number":1,"response":{"id":"g","status":"in_progress","output":[]}})";
    auto item =
        R"({"type":"response.output_item.added","output_index":0,"item":{"type":"message","id":"m","role":"assistant","status":"in_progress","content":[]}})";
    auto block = R"({"type":"response.content_part.added","output_index":0,"content_index":0,"part":{"type":"output_text","text":""}})";
    auto delta = R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"hi"})";
    auto text_done = R"({"type":"response.output_text.done","output_index":0,"content_index":0,"text":"hi"})";
    auto block_done = R"({"type":"response.content_part.done","output_index":0,"content_index":0,"part":{"type":"output_text","text":"hi"}})";
    auto item_done =
        R"({"type":"response.output_item.done","output_index":0,"item":{"type":"message","id":"m","status":"completed","role":"assistant","content":[{"type":"output_text","text":"hi"}]}})";
    auto completed =
        R"({"type":"response.completed","response":{"id":"g","status":"completed","output":[{"type":"message","id":"m","status":"completed","role":"assistant","content":[{"type":"output_text","text":"hi"}]}]}})";
    s::ResponsesDecoder decoder("assistant");
    for(auto wire : {created, item, block}) check(std::holds_alternative<m::Activity>(decoder.feed(config2, frame(wire)).first));
    auto text = decoder.feed(config2, frame(delta));
    check(std::get<m::TextDelta>(text.first).text == "hi");
    check(std::holds_alternative<m::Activity>(decoder.feed(config2, frame(text_done)).first));
    check(std::holds_alternative<m::Activity>(decoder.feed(config2, frame(block_done)).first));
    check(std::holds_alternative<m::ItemCommitted>(decoder.feed(config2, frame(item_done)).first));
    auto result = decoder.feed(config2, frame(completed));
    auto* done = std::get_if<m::Completed>(&result.first);
    check(done && std::get<ir::Text>(done->response->message.parts[0]).text == "hi");
    for(auto bad : {item, block, delta, R"({"type":"response.created","response":null})", R"({"type":7})", R"([])"}) {
      s::ResponsesDecoder invalid("assistant");
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    for(auto bad : {R"({"type":"response.output_item.added","output_index":1,"item":{"type":"message","content":[]}})",
                    R"({"type":"response.output_item.added","output_index":0,"item":{"type":"function_call","call_id":2,"name":"test"}})",
                    R"({"type":"response.output_item.added","output_index":0,"item":{"type":"message","content":null}})",
                    R"({"type":"response.in_progress","sequence_number":1,"response":{"id":"g"}})"}) {
      s::ResponsesDecoder invalid("assistant");
      invalid.feed(config2, frame(created));
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    for(auto bad :
        {R"({"type":"response.output_text.delta","output_index":0,"content_index":1,"delta":"bad"})",
         R"({"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":5})",
         R"({"type":"response.content_part.done","output_index":0,"content_index":0,"part":{"type":"output_text","text":"changed"}})", item_done, completed}) {
      s::ResponsesDecoder invalid("assistant");
      for(auto wire : {created, item, block}) invalid.feed(config2, frame(wire));
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    for(auto bad : {R"({"status":"completed","output":[{"type":"reasoning","summary":7}]})",
                    R"({"status":"completed","output":[{"type":"message","content":[{"type":"output_text","text":7}]}]})",
                    R"({"status":"completed","output":[{"type":"function_call","call_id":"a","name":"b","arguments":false}]})",
                    R"({"status":"completed","output":null})", R"({"status":false})"})
      check(protocol(s::ResponsesDecoder::decode(config2, parse(bad), "assistant")));
  }
  {
    auto config2 = config;
    config2.shape = ir::ShapeId{"gemini_interactions"};
    auto created = R"({"event_type":"interaction.created","interaction":{"id":"g","steps":[]}})";
    auto start = R"({"event_type":"step.start","index":0,"step":{"type":"model_output","content":[]}})";
    auto delta = R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"hi"}})";
    auto stop = R"({"event_type":"step.stop","index":0})";
    auto complete =
        R"({"event_type":"interaction.completed","interaction":{"id":"g","status":"completed","steps":[{"type":"model_output","content":[{"type":"text","text":"hi"}]}]}})";
    s::GeminiDecoder decoder("assistant");
    for(auto wire : {created, start}) check(std::holds_alternative<m::Activity>(decoder.feed(config2, frame(wire)).first));
    auto text = decoder.feed(config2, frame(delta));
    check(std::get<m::TextDelta>(text.first).text == "hi");
    check(std::holds_alternative<m::ItemCommitted>(decoder.feed(config2, frame(stop)).first));
    auto result = decoder.feed(config2, frame(complete));
    auto* done = std::get_if<m::Completed>(&result.first);
    check(done && std::get<ir::Text>(done->response->message.parts[0]).text == "hi");
    auto length = s::GeminiDecoder::decode(config2, parse(R"({"status":"incomplete","steps":[]})"), "assistant");
    check(std::get<m::Completed>(length).response->finish_reason == ir::Finish::length);
    auto provider = s::GeminiDecoder::decode(config2, parse(R"({"status":"failed","error":{"message":"refused"}})"), "assistant");
    check(std::get<m::Failure>(provider).kind == m::FailureKind::provider);
    for(auto bad : {start, delta, stop, R"({"event_type":"interaction.created","interaction":null})", R"({"event_type":5})"}) {
      s::GeminiDecoder invalid("assistant");
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    for(auto bad : {R"({"event_type":"step.start","index":1,"step":{"type":"model_output","content":[]}})",
                    R"({"event_type":"step.start","index":0,"step":{"type":"function_call","id":7,"name":"f"}})",
                    R"({"event_type":"step.start","index":0,"step":{"type":"thought","summary":7}})",
                    R"({"event_type":"step.start","index":0,"step":{"type":"thought","signature":false}})"}) {
      s::GeminiDecoder invalid("assistant");
      invalid.feed(config2, frame(created));
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    for(auto bad : {R"({"event_type":"step.delta","index":1,"delta":{"type":"text","text":"bad"}})",
                    R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":5}})",
                    R"({"event_type":"step.delta","index":0,"delta":{"type":"thought_signature","signature":"bad"}})", complete}) {
      s::GeminiDecoder invalid("assistant");
      for(auto wire : {created, start}) invalid.feed(config2, frame(wire));
      check(protocol(invalid.feed(config2, frame(bad)).first));
    }
    {
      s::GeminiDecoder invalid("assistant");
      invalid.feed(config2, frame(created));
      invalid.feed(config2, frame(R"({"event_type":"step.start","index":0,"step":{"type":"thought","signature":"existing"}})"));
      check(
          protocol(invalid.feed(config2, frame(R"({"event_type":"step.delta","index":0,"delta":{"type":"thought_signature","signature":"changed"}})")).first));
    }
    for(auto bad : {R"({"status":"requires_action","steps":[]})", R"({"status":"completed","steps":[{"type":"model_output","content":false}]})",
                    R"({"status":"completed","steps":[{"type":"function_call","id":"c","name":"f","arguments":[]} ]})",
                    R"({"status":"completed","steps":[{"type":"thought","summary":[{"type":"text","text":null}]}]})"})
      check(protocol(s::GeminiDecoder::decode(config2, parse(bad), "assistant")));
  }
  {
    for(auto invalid : {std::string("\xc0\x80", 2), std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4), std::string("\xe2\x82", 2)}) {
      check(!s::valid_utf8(invalid));
      check(std::holds_alternative<m::Failure>(s::dump_wire(ir::Json(invalid))));
      auto object = ir::Json::object();
      object[invalid] = 1;
      check(std::holds_alternative<m::Failure>(s::dump_wire(object)));
    }
    auto valid = s::dump_wire(ir::Json{{"中文", "🐔\n"}});
    check(std::holds_alternative<std::string>(valid) && parse(std::get<0>(valid)) == ir::Json({{"中文", "🐔\n"}}));
    check(std::holds_alternative<m::Failure>(s::dump_wire(ir::Json(std::numeric_limits<double>::quiet_NaN()))));
    check(std::holds_alternative<m::Failure>(s::dump_wire(ir::Json::binary({1, 2}))));
    ir::Json deep = 0;
    for(unsigned i = 0; i < 130; ++i) deep = ir::Json::array({std::move(deep)});
    auto limit = s::dump_wire(deep);
    check(std::get<m::Failure>(limit).ir_error == ir::ErrorKind::limit);
    struct RefusingStorage final : m::WireStorage {
      unsigned calls = 0;
      http::UploadChunk seal(std::string) override {
        ++calls;
        return {};
      }
    } storage;
    s::WireArray candidate;
    candidate.tail.push_back({{"role", "user"}, {"content", "ok"}});
    auto failure = candidate.freeze(storage);
    check(failure && failure->kind == m::FailureKind::unavailable && candidate.frozen.empty() && candidate.frozen_items == 0);
    s::WireWriter writer(storage);
    writer.root(ir::Json{{"field", "ok"}}, {});
    auto refusal = std::move(writer).finish();
    check(std::get<m::Failure>(refusal).kind == m::FailureKind::unavailable && storage.calls == 2);
  }
  auto absent = s::validate_basic(config, {});
  check(absent && absent->kind == m::FailureKind::invalid_request && absent->ir_error == ir::ErrorKind::schema);
  ir::Message msg;
  msg.role = ir::Role::user;
  msg.message_id = "user";
  msg.parts.emplace_back(ir::Text{"test"});
  auto messages = ir::NativeValues::seal_messages({std::move(msg)});
  check(std::holds_alternative<ir::MessageBatch>(messages));
  ir::Request request;
  request.messages = std::move(std::get<ir::MessageBatch>(messages));
  request.policy.max_output_tokens = 1;
  auto valid = ir::NativeValues::seal_request(request);
  check(std::holds_alternative<ir::RequestRef>(valid) && !s::validate_basic(config, std::get<ir::RequestRef>(valid)));
  request.metadata["unsupported"] = true;
  auto invalid = ir::NativeValues::seal_request(std::move(request));
  auto refused = s::validate_basic(config, std::get<ir::RequestRef>(invalid));
  check(refused && refused->kind == m::FailureKind::unsupported && refused->extent == m::Extent::not_submitted);
  for(auto value : {ir::Json::object(), ir::Json{{"input_tokens", -1}}, ir::Json{{"input_tokens", 1.5}}}) {
    auto result = decode(std::move(value));
    auto* f = std::get_if<m::Failure>(&result);
    check(f && f->kind == m::FailureKind::protocol && f->ir_error == ir::ErrorKind::schema);
  }
  {
    auto io = std::make_shared<Io>();
    auto state = std::make_shared<Settlement>();
    auto op = exchange(io, state);
    op->start({1});
    io->emit(http::Head{200, {}, http::ReceivedFraming::bytes});
    io->emit(http::Chunk{"{\"input_tokens\":13}"});
    check(!state->result);
    io->emit(http::End{});
    check(state->result && state->state == s::JoinState::joined && std::get<m::Counted>(*state->result).input_tokens == 13);
  }
  {
    auto io = std::make_shared<Io>();
    auto state = std::make_shared<Settlement>();
    auto op = exchange(io, state);
    op->start({1});
    io->emit(http::Chunk{"body without head"});
    check(io->cancels == 1 && !state->result);
    io->emit(http::Cancelled{});
    check(state->result && state->state == s::JoinState::joined && std::get<m::Failure>(*state->result).kind == m::FailureKind::protocol);
  }
  {
    auto io = std::make_shared<Io>();
    io->refusals = 1;
    auto state = std::make_shared<Settlement>();
    auto op = exchange(io, state);
    op->start({1});
    check(io->cancels == 1 && !state->result && io->pending.has_value());
    io->emit(http::Cancelled{});
    check(state->result && state->state == s::JoinState::joined && std::get<m::Failure>(*state->result).kind == m::FailureKind::unavailable);
  }
  {
    auto io = std::make_shared<Io>();
    io->refusals = 2;
    auto state = std::make_shared<Settlement>();
    auto op = exchange(io, state);
    op->start({1});
    check(state->result && state->state == s::JoinState::unresolved && std::get<m::Failure>(*state->result).extent == m::Extent::unknown);
  }
}
