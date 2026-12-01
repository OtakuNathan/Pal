#include "shape_validation.hpp"
#include "json_exchange.hpp"
#include "semantic_draft.hpp"
#include <type_traits>
#include <cstdlib>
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
int main() {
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
