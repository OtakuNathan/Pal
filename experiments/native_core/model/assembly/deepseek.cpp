#include "pal_native/model_assembly.hpp"
#include "deepseek/body.hpp"
#include <map>

namespace pal::native_v1::model {
namespace {
using namespace deepseek;
Failure hook_failure(std::string diagnostic, Extent extent = Extent::submitted) {
  return {FailureKind::protocol, extent, std::move(diagnostic), {}, nullptr, ir::ErrorKind::schema};
}
void add_part(lease::access::exclusive_access<std::vector<ir::Part>> parts, ir::Part part) {
  parts.write([part = std::move(part)](auto& values) mutable {
    if(auto* text = std::get_if<ir::Text>(&part)) {
      if(text->text.empty()) return;
      if(!values.empty())
        if(auto* previous = std::get_if<ir::Text>(&values.back())) {
          previous->text += text->text;
          return;
        }
    }
    if(auto* reason = std::get_if<ir::Reasoning>(&part)) {
      if(reason->text.empty() && !reason->redacted) return;
      if(!values.empty())
        if(auto* previous = std::get_if<ir::Reasoning>(&values.back()); previous && previous->redacted == reason->redacted) {
          previous->text += reason->text;
          return;
        }
    }
    values.push_back(std::move(part));
  });
}
std::string replay_text(ir::MessageView message) {
  if(!message.replay || !message.replay->payload.is_object()) return {};
  // Provider-private recovery data is read only from its own replay.
  auto const& replay = *message.replay;
  auto field_text = [](ir::Json const& node, char const* field) {
    if(!node.is_object()) return std::string{};
    auto value = node.find(field);
    return value != node.end() && value->is_string() ? value->get<std::string>() : std::string{};
  };
  std::string text;
  if(replay.shape.value == "anthropic_messages") {
    auto content = replay.payload.find("content");
    if(content != replay.payload.end() && content->is_array())
      for(auto const& block : *content)
        if(field_text(block, "type") == "text") text += field_text(block, "text");
  } else if(replay.shape.value == "openai_completion") {
    auto raw = replay.payload.find("message");
    if(raw != replay.payload.end()) text = field_text(*raw, "content");
  } else if(replay.shape.value == "openai_response") {
    auto output = replay.payload.find("output");
    if(output != replay.payload.end() && output->is_array())
      for(auto const& item : *output)
        if(field_text(item, "type") == "message") {
          auto content = item.find("content");
          if(content != item.end() && content->is_array())
            for(auto const& block : *content) {
              auto kind = field_text(block, "type");
              if(kind == "output_text") text += field_text(block, "text");
              else if(kind == "refusal") text += field_text(block, "refusal");
            }
        }
  }
  return text;
}
ir::Result<std::string> recovery_prefix(ir::RequestRef request) {
  if(!request || !request->messages) return grammar_error("DeepSeek missing request");
  std::vector<ir::MessageRange> active;
  // Never scan frozen L. A recovery continuation is part of current R.
  if(request->active_input)
    for(auto slice : request->active_input->slices()) active.push_back(slice.messages());
  active.emplace_back(*request->messages);
  bool checked = false, stop = false;
  std::vector<std::string> fragments;
  for(auto it = active.rbegin(); it != active.rend() && !stop; ++it) {
    for(auto n = it->size(); n > 0; --n) {
      auto message = (*it)[n - 1];
      if(!checked) {
        checked = true;
        if(message.semantic_kind != "output_continuation") return std::string{};
      }
      if(message.role == ir::Role::user && message.semantic_kind == "output_continuation") continue;
      auto flag = message.metadata.lookup("preserve_replay_for_output_recovery");
      if(message.role == ir::Role::assistant && flag && flag->is_boolean() && flag->get<bool>()) {
        auto text = replay_text(message);
        if(text.empty()) return grammar_error("DeepSeek recovery replay has no text");
        fragments.push_back(std::move(text));
      } else {
        stop = true;
        break;
      }
    }
  }
  std::string out;
  for(auto it = fragments.rbegin(); it != fragments.rend(); ++it) out += *it;
  return out;
}
class DeepSeekStream final : public ResponseHook {
  BodyGate gate_;
  std::string recovery_, source_text_, source_reason_, deferred_;
  std::vector<ir::Part> projected_;
  std::map<std::string, ir::ToolCall, std::less<>> calls_;
  bool thinking_, structured_ = false, text_boundary_ = false, streamed_ = false;

  void part(ir::Part value) { add_part(lease::access::make_rw(projected_), std::move(value)); }
  static HookBatch push(HookBatch batch, Observation value) {
    if(std::holds_alternative<Activity>(batch.first)) batch.first = std::move(value);
    else batch.tail.push_back(std::move(value));
    return batch;
  }
  HookBatch safe_text(HookBatch result, std::string text, bool final = false) {
    auto safe = gate_.feed(std::move(text), final);
    if(!safe.empty()) {
      part(ir::Text{safe});
      result = push(std::move(result), TextDelta{std::move(safe)});
    }
    return result;
  }
  HookBatch text(std::string value) {
    HookBatch result;
    source_text_ += value;
    if(!recovery_.empty()) return result;
    if(thinking_ && !structured_ && !text_boundary_) {
      deferred_ += value;
      auto close = deferred_.find("</think>");
      if(close == std::string::npos) return result;
      auto reason = deferred_.substr(0, close);
      if(reason.starts_with("<think>")) reason.erase(0, 7);
      value = deferred_.substr(close + 8);
      deferred_.clear();
      text_boundary_ = true;
      if(!reason.empty()) {
        part(ir::Reasoning{reason});
        result = push(std::move(result), ReasoningDelta{std::move(reason)});
      }
    }
    result = safe_text(std::move(result), std::move(value));
    return result;
  }
  HookBatch reasoning(ReasoningDelta value) {
    HookBatch result;
    structured_ = true;
    source_reason_ += value.text;
    if(!value.text.empty() || value.redacted) {
      part(ir::Reasoning{value.text, value.redacted});
      result = push(std::move(result), std::move(value));
    }
    if(!deferred_.empty()) {
      auto text = std::exchange(deferred_, {});
      result = safe_text(std::move(result), std::move(text));
    }
    return result;
  }
  HookBatch tool(ir::ToolCall call) {
    if(calls_.contains(call.call_id)) return {};
    calls_.emplace(call.call_id, call);
    part(call);
    return {ToolDelta{std::move(call)}, {}};
  }
  HookBatch fail(Completed completed, std::string diagnostic) {
    auto failed = hook_failure(std::move(diagnostic));
    failed.evidence = std::move(completed.evidence);
    if(completed.response) failed.evidence.usage = completed.response->usage;
    failed.diagnostic_frames = std::move(completed.diagnostic_frames);
    return {std::move(failed), {}};
  }
  HookBatch finish(Completed completed) {
    if(!completed.response) return fail(std::move(completed), "DeepSeek missing typed response");
    auto candidate = *completed.response;
    std::string cumulative_text, cumulative_reason;
    std::vector<ir::Reasoning> existing_reason;
    HookBatch result;
    // A non-streaming shape publishes only Completed. The same lexical
    // fold consumes its parts in order; it never emits pre-join receipts.
    for(auto const& p : candidate.message.parts) {
      if(auto* value = std::get_if<ir::Text>(&p)) {
        cumulative_text += value->text;
        if(!streamed_) (void)text(value->text);
      } else if(auto* value = std::get_if<ir::Reasoning>(&p)) {
        cumulative_reason += value->text;
        existing_reason.push_back(*value);
        if(!streamed_) (void)reasoning({value->text, value->redacted});
      } else if(auto* value = std::get_if<ir::ToolCall>(&p)) {
        if(!streamed_) (void)tool(*value);
      } else return fail(std::move(completed), "DeepSeek unsupported semantic response part");
    }
    if(!cumulative_text.starts_with(source_text_) || !cumulative_reason.starts_with(source_reason_))
      return fail(std::move(completed), "DeepSeek stream diverged from terminal");
    if(!recovery_.empty()) {
      // A continuation is provider-private until the whole envelope closes.
      deferred_.clear();
    } else {
      auto remaining = std::exchange(deferred_, {});
      remaining += cumulative_text.substr(source_text_.size());
      result = safe_text(std::move(result), std::move(remaining), true);
    }
    auto reason_tail = cumulative_reason.substr(source_reason_.size());
    if(!reason_tail.empty()) part(ir::Reasoning{std::move(reason_tail)});
    for(auto const& p : candidate.message.parts)
      if(auto* value = std::get_if<ir::ToolCall>(&p); value && !calls_.contains(value->call_id)) {
        auto receipt = tool(*value);
        if(streamed_) result = push(std::move(result), std::move(receipt.first));
      }

    bool hidden = gate_.hidden() || !recovery_.empty();
    candidate.message.state = ir::State::complete;
    if(hidden && candidate.finish_reason == ir::Finish::length) {
      candidate.message.parts = std::move(projected_);
      candidate.message.metadata["preserve_replay_for_output_recovery"] = true;
    } else if(hidden) {
      if(candidate.finish_reason != ir::Finish::stop && candidate.finish_reason != ir::Finish::tool_calls)
        return fail(std::move(completed), "DeepSeek protocol in unsuccessful response");
      auto parsed = parse_envelope(recovery_ + cumulative_text, !calls_.empty());
      if(auto* error = std::get_if<ir::Error>(&parsed)) return fail(std::move(completed), std::string(error->diagnostic));
      auto envelope = std::move(std::get<0>(parsed));
      auto split = split_prefix(std::move(envelope.prefix), thinking_, !existing_reason.empty());
      if(auto* error = std::get_if<ir::Error>(&split)) return fail(std::move(completed), std::string(error->diagnostic));
      auto prefix = std::move(std::get<0>(split));
      candidate.message.parts.clear();
      for(auto& reason : existing_reason) candidate.message.parts.emplace_back(std::move(reason));
      if(recovery_.empty()) {
        if(!prefix.reasoning.empty()) candidate.message.parts.emplace_back(ir::Reasoning{std::move(prefix.reasoning)});
        if(!prefix.text.empty()) candidate.message.parts.emplace_back(ir::Text{std::move(prefix.text)});
      }
      if(calls_.empty()) {
        auto id = candidate.message.message_id;
        std::erase(id, '-');
        std::size_t index = 0;
        for(auto& invocation : envelope.calls) {
          ir::ToolCall call{"call_ds_" + id + "_" + std::to_string(index++), std::move(invocation.name), std::move(invocation.arguments)};
          if(streamed_) result = push(std::move(result), ToolDelta{call});
          candidate.message.parts.emplace_back(std::move(call));
        }
        candidate.message.metadata["protocol_tool_inventory_adapted"] = true;
      } else {
        // Preserve native provider order rather than the lookup map order.
        for(auto& p : projected_)
          if(std::holds_alternative<ir::ToolCall>(p)) candidate.message.parts.push_back(std::move(p));
      }
      candidate.finish_reason = ir::Finish::tool_calls;
      candidate.message.replay.reset();
    } else {
      candidate.message.parts = std::move(projected_);
      candidate.message.replay.reset();
      if(candidate.message.parts.empty()) return fail(std::move(completed), "DeepSeek response has no semantic parts");
    }
    auto sealed = ir::NativeValues::seal_response(std::move(candidate));
    if(auto* error = std::get_if<ir::Error>(&sealed)) return fail(std::move(completed), std::string(error->diagnostic));
    completed.response = std::move(std::get<0>(sealed));
    completed.replay = ReplayProof::unproven;
    if(!streamed_) return {std::move(completed), {}};
    result = push(std::move(result), std::move(completed));
    return result;
  }

public:
  DeepSeekStream(bool thinking, std::string prefix) : recovery_(std::move(prefix)), thinking_(thinking) {}
  HookBatch observe(Observation value) noexcept override {
    if(auto* received = std::get_if<TextDelta>(&value)) {
      streamed_ = true;
      return text(std::move(received->text));
    }
    if(auto* received = std::get_if<ReasoningDelta>(&value)) {
      streamed_ = true;
      return reasoning(std::move(*received));
    }
    if(auto* received = std::get_if<ToolDelta>(&value)) {
      streamed_ = true;
      return tool(std::move(received->call));
    }
    if(auto* committed = std::get_if<ItemCommitted>(&value)) {
      if(committed->kind != ItemKind::tool_call) return {};
    }
    if(auto* completed = std::get_if<Completed>(&value)) return finish(std::move(*completed));
    return {std::move(value), {}};
  }
};
class DeepSeekHooks final : public ModelResponseHooks {
public:
  ir::Result<ir::Json> normalize_tool_input(std::string name, ir::Json value) const noexcept override {
    return normalize_input(std::move(name), std::move(value));
  }
  bool requires_reasoning_signature() const noexcept override { return false; }
  HookStart start(ir::RequestRef request) const noexcept override {
    auto prefix = recovery_prefix(request);
    if(auto* error = std::get_if<ir::Error>(&prefix)) return hook_failure(std::string(error->diagnostic), Extent::not_submitted);
    bool thinking = request->policy.thinking_level && *request->policy.thinking_level != ir::Thinking::off;
    return std::unique_ptr<ResponseHook>(std::make_unique<DeepSeekStream>(thinking, std::move(std::get<0>(prefix))));
  }
};
class DeepSeekAssembler final : public ModelAssembler {
public:
  ServiceBinding bind(EndpointConfig config, IoPorts ports, std::unique_ptr<ShapeFactory> shape, StrategyAccess strategy) noexcept override {
    if(!shape || config.model_id.empty() || config.base_url.empty()) return {{RegistryCode::invalid_identity}};
    // This model image currently certifies the Messages raw tool grammar.
    if(config.shape.value != "anthropic_messages") return {{RegistryCode::bind_refused}};
    static const DeepSeekHooks hooks;
    config.strategy.emplace(std::move(strategy));
    config.response_hooks.emplace(lease::access::make_ro(static_cast<ModelResponseHooks const&>(hooks)));
    return shape->bind(std::move(config), std::move(ports));
  }
};
ModelAssembler* create() noexcept { return new DeepSeekAssembler; }
void destroy(ModelAssembler* value) noexcept { delete value; }
}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const* pal_model_assembly_v1() noexcept {
  using namespace pal::native_v1::model;
  static constexpr ModelAssemblyV1 descriptor{module_abi, sizeof(ModelAssemblyV1), "deepseek_assembly", create, destroy};
  return &descriptor;
}
