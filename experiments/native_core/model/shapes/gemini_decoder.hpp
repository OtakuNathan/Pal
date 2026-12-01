#pragma once
#include "codec_values.hpp"
#define SM_DEF "interaction_step_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::shapes {
#define GEMINI_REQUIRE(condition, diagnostic)                                                                                                                  \
  do {                                                                                                                                                         \
    if(!(condition)) return semantic_error(diagnostic);                                                                                                        \
  } while(false)
#define GEMINI_STATUS(expression)                                                                                                                              \
  do {                                                                                                                                                         \
    if(auto error = (expression)) return *error;                                                                                                               \
  } while(false)
#define GEMINI_TRY(name, expression)                                                                                                                           \
  auto name##_result = (expression);                                                                                                                           \
  if(auto* error = std::get_if<ir::Error>(&name##_result)) return *error;                                                                                      \
  auto name = std::move(std::get<0>(name##_result))

inline bool interaction_evidence(ir::Json const& value, char const* key) {
  auto found = value.find(key);
  return found != value.end() && !found->is_null() && !found->empty();
}
inline ir::Status gemini_signature(ir::Json const& step) {
  GEMINI_REQUIRE(step.is_object() && (!present(step, "signature") || step.at("signature").is_string()), "invalid interaction signature");
  return {};
}
inline ir::Result<ir::ToolCall> gemini_call(ir::Json const& step) {
  GEMINI_STATUS(require_fields_result(step, {"type", "id", "name", "arguments", "signature"}));
  GEMINI_STATUS(gemini_signature(step));
  GEMINI_REQUIRE(step.contains("type") && step.at("type") == "function_call", "invalid interaction call");
  GEMINI_TRY(id, required_text(step, "id"));
  GEMINI_TRY(name, required_text(step, "name"));
  return typed_call_result(std::move(id), std::move(name), present(step, "arguments") ? step.at("arguments") : ir::Json::object());
}
inline ir::Result<std::string> gemini_block_text(ir::Json const& part) {
  GEMINI_STATUS(require_fields_result(part, {"type", "text"}));
  GEMINI_REQUIRE(part.contains("type") && part.at("type") == "text", "unsupported interaction content");
  return required_text(part, "text");
}
inline ir::Status gemini_blocks(ir::Json const& step, bool thought) {
  if(thought) GEMINI_STATUS(require_fields_result(step, {"type", "id", "summary", "signature"}));
  else GEMINI_STATUS(require_fields_result(step, {"type", "id", "content", "signature"}));
  GEMINI_REQUIRE(!present(step, "id") || step.at("id").is_string(), "invalid step id");
  GEMINI_STATUS(gemini_signature(step));
  GEMINI_REQUIRE(step.contains("type") && step.at("type") == (thought ? "thought" : "model_output"), "unexpected interaction step type");
  auto key = thought ? "summary" : "content";
  GEMINI_REQUIRE(!present(step, key) || step.at(key).is_array(), "invalid interaction block list");
  return {};
}
inline ir::Result<ObservationBatchCore> read_gemini_step(SemanticDraftCore& draft, ir::Json const& step, std::size_t index, bool commit = true,
                                                         bool open = false) {
  GEMINI_TRY(kind, required_text(step, "type"));
  ObservationBatchCore observations;
  ItemKind item_kind;
  std::optional<std::string> call_id;
  if(kind == "function_call") {
    GEMINI_TRY(call, gemini_call(step));
    call_id = call.call_id;
    item_kind = ItemKind::tool_call;
    if(!open) {
      GEMINI_TRY(observed, draft.call_result(std::move(call)));
      GEMINI_STATUS(observations.add_result(std::move(observed)));
    }
  } else if(kind == "model_output" || kind == "thought") {
    bool thought = kind == "thought";
    item_kind = thought ? ItemKind::reasoning : ItemKind::message;
    GEMINI_STATUS(gemini_blocks(step, thought));
    auto key = thought ? "summary" : "content";
    if(present(step, key))
      for(auto const& part : step.at(key)) {
        GEMINI_TRY(text, gemini_block_text(part));
        GEMINI_TRY(observed, thought ? draft.reason_result(std::move(text)) : draft.append_result(std::move(text)));
        GEMINI_STATUS(observations.add_result(std::move(observed)));
      }
  } else return semantic_error("unsupported interaction step");
  if(commit) {
    GEMINI_TRY(id, item_identity_result(draft, step, index));
    GEMINI_TRY(observed, draft.commit_result(std::move(id), item_kind, std::move(call_id)));
    GEMINI_STATUS(observations.add_result(std::move(observed)));
  }
  return observations;
}
inline ir::Result<bool> same_gemini_content(ir::Json const& left, ir::Json const& right) {
  GEMINI_TRY(kind, required_text(left, "type"));
  GEMINI_TRY(right_kind, required_text(right, "type"));
  if(kind != right_kind) return false;
  GEMINI_STATUS(gemini_signature(left));
  GEMINI_STATUS(gemini_signature(right));
  if(present(left, "signature") && !left.at("signature").get_ref<std::string const&>().empty() &&
     (!present(right, "signature") || left.at("signature") != right.at("signature")))
    return false;
  if(kind == "function_call") {
    GEMINI_TRY(a, gemini_call(left));
    GEMINI_TRY(b, gemini_call(right));
    return a.call_id == b.call_id && a.name == b.name && equivalent_json(a.arguments, b.arguments);
  }
  bool thought = kind == "thought";
  GEMINI_STATUS(gemini_blocks(left, thought));
  GEMINI_STATUS(gemini_blocks(right, thought));
  auto key = thought ? "summary" : "content";
  auto n = present(left, key) ? left.at(key).size() : 0, m = present(right, key) ? right.at(key).size() : 0;
  if(n != m) return false;
  for(std::size_t i = 0; i < n; ++i) {
    GEMINI_TRY(a, gemini_block_text(left.at(key)[i]));
    GEMINI_TRY(b, gemini_block_text(right.at(key)[i]));
    if(a != b) return false;
  }
  return true;
}
struct InteractionStepMachine final : jacquard::InteractionStepPhase::Machine<InteractionStepMachine> {
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, InteractionStepMachine&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(InteractionStepMachine::validate_rulebook());
class GeminiDecoder final {
  using Phase = InteractionStepMachine;
  Phase phase;
  SemanticDraftCore draft;
  StreamUsageCore usage{false};
  ir::Json steps = ir::Json::array();
  std::optional<ir::Json> active;
  std::string raw_arguments;
  template <Phase::Event E> void transition() noexcept {
    if(!phase.dispatch<E>()) {
      std::fputs("native interaction step phase invariant\n", stderr);
      std::terminate();
    }
  }
  ir::Status observe(ir::Json const& interaction) {
    GEMINI_STATUS(draft.identity_result(interaction));
    GEMINI_REQUIRE(!interaction_evidence(interaction, "previous_interaction_id"), "unexpected interaction parent");
    if(!present(interaction, "usage")) return {};
    auto const& v = interaction.at("usage");
    GEMINI_STATUS(require_fields_result(v, {"total_input_tokens", "total_output_tokens", "total_cached_tokens", "total_thought_tokens", "total_tokens"}));
    GEMINI_STATUS(usage.input_result(v, "total_input_tokens"));
    GEMINI_STATUS(usage.output_result(v, "total_output_tokens"));
    GEMINI_STATUS(usage.cached_result(v, "total_cached_tokens"));
    return usage.reasoning_result(v, "total_thought_tokens");
  }
  ir::Status index_check(ir::Json const& value) const {
    GEMINI_TRY(index, required_counter(value, "index"));
    GEMINI_REQUIRE(phase.state() == Phase::State::StepOpen && active && std::uint64_t(index) == steps.size(), "interaction event outside active step");
    return {};
  }
  ir::Result<Observation> settle(EndpointConfig const& config, ir::Json const& interaction) {
    GEMINI_STATUS(observe(interaction));
    GEMINI_REQUIRE(!active && (phase.state() == Phase::State::Waiting || phase.state() == Phase::State::BetweenSteps),
                   "interaction terminal with unclosed step");
    GEMINI_TRY(status, required_text(interaction, "status"));
    if(status == "failed" || present(interaction, "error") || interaction_evidence(interaction, "errors")) return Observation(provider_failure(interaction));
    GEMINI_REQUIRE(status == "completed" || status == "incomplete" || status == "requires_action", "unsupported interaction terminal status");
    if(present(interaction, "steps")) {
      auto const& final = interaction.at("steps");
      GEMINI_REQUIRE(final.is_array(), "invalid interaction steps");
      if(steps.empty()) {
        for(auto const& step : final) {
          GEMINI_TRY(read, read_gemini_step(draft, step, steps.size()));
          (void)read;
          steps.push_back(step);
        }
      } else {
        GEMINI_REQUIRE(steps.size() == final.size(), "interaction final step count mismatch");
        for(std::size_t i = 0; i < steps.size(); ++i) {
          GEMINI_TRY(a, item_identity_result(draft, steps[i], i));
          GEMINI_TRY(b, item_identity_result(draft, final[i], i));
          GEMINI_REQUIRE(a == b, "interaction step identity changed");
          GEMINI_TRY(same, same_gemini_content(steps[i], final[i]));
          GEMINI_REQUIRE(same, "interaction final step content mismatch");
        }
        steps = final;
      }
    }
    GEMINI_REQUIRE(status != "requires_action" || draft.has_tools(), "interaction requires action without tool");
    GEMINI_STATUS(draft.mark_result(status == "incomplete" ? ir::Finish::length : draft.has_tools() ? ir::Finish::tool_calls : ir::Finish::stop));
    GEMINI_TRY(accounting, usage.finish_result());
    auto result = status == "incomplete" && !draft.has_parts() ? std::move(draft).seal_empty_length_result(config, std::move(steps), std::move(accounting))
                                                               : std::move(draft).seal_result(config, {{"steps", std::move(steps)}}, std::move(accounting));
    if(std::holds_alternative<ir::ResponseRef>(result)) transition<Phase::Event::Settle>();
    return response_observation(std::move(result));
  }
  ir::Result<ObservationBatchCore> feed_result(EndpointConfig const& config, http::SseEvent const& frame) {
    GEMINI_REQUIRE(frame.data != "[DONE]", "interaction stream lacks semantic terminal");
    GEMINI_TRY(value, ir::parse_json(frame.data));
    GEMINI_REQUIRE(value.is_object(), "invalid interaction event");
    if(!present(value, "event_type")) {
      if(present(value, "error") || interaction_evidence(value, "errors")) return ObservationBatchCore(provider_failure(std::move(value)));
      GEMINI_TRY(result, settle(config, value));
      return ObservationBatchCore(std::move(result));
    }
    GEMINI_TRY(type, required_text(value, "event_type"));
    GEMINI_STATUS(event_identity_result(frame, type));
    if(type == "error") return ObservationBatchCore(provider_failure(std::move(value)));
    if(type == "interaction.created" || type == "interaction.status_update") {
      GEMINI_REQUIRE(value.contains("interaction") && (type != "interaction.created" || phase.state() == Phase::State::Waiting) &&
                         phase.state() != Phase::State::Settled,
                     "invalid interaction start");
      auto const& interaction = value.at("interaction");
      GEMINI_STATUS(observe(interaction));
      GEMINI_REQUIRE(!interaction_evidence(interaction, "steps"), "unexpected interaction start steps");
      if(type == "interaction.created") transition<Phase::Event::Start>();
      else transition<Phase::Event::Progress>();
      return ObservationBatchCore(Activity{});
    }
    if(type == "interaction.completed") {
      GEMINI_REQUIRE(value.contains("interaction"), "missing interaction terminal");
      GEMINI_TRY(result, settle(config, value.at("interaction")));
      return ObservationBatchCore(std::move(result));
    }
    GEMINI_REQUIRE(phase.state() != Phase::State::Waiting && phase.state() != Phase::State::Settled, "interaction step event outside active stream");
    if(type == "step.start") {
      GEMINI_TRY(index, required_counter(value, "index"));
      GEMINI_REQUIRE(phase.state() == Phase::State::BetweenSteps && !active && std::uint64_t(index) == steps.size() && value.contains("step"),
                     "invalid interaction step start");
      auto const& step = value.at("step");
      GEMINI_TRY(observed, read_gemini_step(draft, step, steps.size(), false, true));
      active = step;
      raw_arguments.clear();
      transition<Phase::Event::Open>();
      return observed;
    }
    if(type == "step.delta") {
      GEMINI_STATUS(index_check(value));
      GEMINI_REQUIRE(value.contains("delta"), "missing interaction delta");
      auto const& delta = value.at("delta");
      GEMINI_TRY(kind, required_text(delta, "type"));
      auto step_kind = active->at("type").get<std::string>();
      Observation observed = Activity{};
      if(kind == "text" && step_kind == "model_output") {
        GEMINI_STATUS(require_fields_result(delta, {"type", "text"}));
        GEMINI_TRY(text, required_text(delta, "text"));
        auto& parts = (*active)["content"];
        if(parts.is_null()) parts = ir::Json::array();
        if(parts.empty()) parts.push_back({{"type", "text"}, {"text", ""}});
        parts.back().at("text").get_ref<std::string&>() += text;
        GEMINI_TRY(result, draft.append_result(std::move(text)));
        observed = std::move(result);
      } else if(kind == "thought_summary" && step_kind == "thought") {
        GEMINI_STATUS(require_fields_result(delta, {"type", "content"}));
        GEMINI_REQUIRE(delta.contains("content"), "missing interaction thought summary");
        auto const& block = delta.at("content");
        GEMINI_TRY(text, gemini_block_text(block));
        auto& summary = (*active)["summary"];
        if(summary.is_null()) summary = ir::Json::array();
        summary.push_back(block);
        GEMINI_TRY(result, draft.reason_result(std::move(text)));
        observed = std::move(result);
      } else if(kind == "thought_signature" && step_kind == "thought") {
        GEMINI_STATUS(require_fields_result(delta, {"type", "signature"}));
        GEMINI_TRY(signature, required_text(delta, "signature"));
        GEMINI_REQUIRE(!blank(signature) && (!present(*active, "signature") || active->at("signature").get_ref<std::string const&>().empty() ||
                                             active->at("signature") == signature),
                       "interaction signature changed");
        (*active)["signature"] = std::move(signature);
      } else if(kind == "arguments_delta" && step_kind == "function_call") {
        GEMINI_STATUS(require_fields_result(delta, {"type", "arguments"}));
        GEMINI_REQUIRE(!present(*active, "arguments") || active->at("arguments").empty(), "mixed interaction argument representations");
        GEMINI_TRY(fragment, required_text(delta, "arguments"));
        raw_arguments += fragment;
      } else return semantic_error("unsupported interaction delta");
      transition<Phase::Event::Delta>();
      return ObservationBatchCore(std::move(observed));
    }
    if(type == "step.stop") {
      GEMINI_STATUS(index_check(value));
      ObservationBatchCore observations;
      auto kind = active->at("type").get<std::string>();
      GEMINI_TRY(item_id, item_identity_result(draft, *active, steps.size()));
      if(kind == "function_call") {
        if(!raw_arguments.empty()) {
          GEMINI_TRY(args, parse_arguments_result(raw_arguments));
          (*active)["arguments"] = std::move(args);
        } else if(!present(*active, "arguments")) (*active)["arguments"] = ir::Json::object();
        GEMINI_TRY(call, gemini_call(*active));
        auto id = call.call_id;
        GEMINI_TRY(observed, draft.call_result(std::move(call)));
        GEMINI_STATUS(observations.add_result(std::move(observed)));
        GEMINI_TRY(committed, draft.commit_result(std::move(item_id), ItemKind::tool_call, std::move(id)));
        GEMINI_STATUS(observations.add_result(std::move(committed)));
      } else {
        GEMINI_TRY(committed, draft.commit_result(std::move(item_id), kind == "thought" ? ItemKind::reasoning : ItemKind::message));
        GEMINI_STATUS(observations.add_result(std::move(committed)));
      }
      steps.push_back(std::move(*active));
      active.reset();
      transition<Phase::Event::Close>();
      return observations;
    }
    return semantic_error("unsupported interaction event");
  }

public:
  explicit GeminiDecoder(std::string id) : draft(std::move(id)) {}
  ObservationBatchCore feed(EndpointConfig const& config, http::SseEvent const& frame) {
    auto result = feed_result(config, frame);
    if(auto* error = std::get_if<ir::Error>(&result)) return ir_protocol_failure(*error);
    return std::move(std::get<0>(result));
  }
  Observation finish(EndpointConfig const&) && { return ir_protocol_failure(semantic_error("interaction stream missing semantic terminal")); }
  static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
    if(present(value, "error") || interaction_evidence(value, "errors") || (present(value, "status") && value.at("status") == "failed"))
      return provider_failure(std::move(value));
    GeminiDecoder decoder(std::move(id));
    auto result = decoder.settle(config, value);
    if(auto* error = std::get_if<ir::Error>(&result)) return ir_protocol_failure(*error);
    return std::move(std::get<0>(result));
  }
};
#undef GEMINI_REQUIRE
#undef GEMINI_STATUS
#undef GEMINI_TRY
}
