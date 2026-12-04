#include "replay_repair.hpp"
#include "cache_affinity.hpp"
#include "tool_wire.hpp"
#include "completion_decoder.hpp"
namespace pal::native_v1::model::shapes {
struct CompletionConverter {
  static constexpr char const* shape = "openai_completion";
  static constexpr SemanticFeatures features{true, true, false, true};
  static bool validate_model_option(std::string_view key, ir::Json const& value) {
    return key == "cache_affinity" ? cache_affinity_option(value) : generation_option(key, value);
  }

  static ShapeResult<ir::Json> call_wire(ir::ToolCall const& call) {
    auto argument = argument_string(call.arguments);
    if(auto* error = std::get_if<Failure>(&argument)) return std::move(*error);
    return ir::Json{{"id", call.call_id}, {"type", "function"}, {"function", {{"name", call.name}, {"arguments", std::move(std::get<0>(argument))}}}};
  }
  struct ProjectionState {
    WireArray head, messages;
    bool leading = true;
  };
  static ShapeStatus append_projection(EndpointConfig const& config, ProjectionState& state, ir::MessageRange batch) {
    auto& leading = state.leading;
    for(auto const& m : batch) {
      if(m.role == ir::Role::tool) {
        leading = false;
        auto& messages = state.messages.tail;
        for(auto const& part : m.parts) {
          auto const& result = std::get<ir::ToolResult>(part);
          messages.push_back(
              {{"role", "tool"}, {"tool_call_id", result.call_id}, {"content", ir::Json::array({{{"type", "text"}, {"text", result.content}}})}});
        }
        continue;
      }
      std::string role;
      switch(m.role) {
      case ir::Role::system:
        role = "system";
        break;
      case ir::Role::developer:
        role = m.prompt_region == ir::Region::stable_system || (leading && m.prompt_region != ir::Region::active_dynamic) ? "system" : "user";
        break;
      case ir::Role::user:
        role = "user";
        break;
      case ir::Role::assistant:
        role = "assistant";
        break;
      default:
        return unsupported_request("invalid completion role");
      }
      if(role != "system") leading = false;
      auto& lane = leading ? state.head : state.messages;
      auto& messages = lane.tail;
      if(m.replay) {
        auto const& payload = m.replay->payload;
        if(!payload.is_object() || payload.size() != 1) return unsupported_request("completion replay envelope");
        SemanticDraftCore replay(m.message_id);
        if(auto batch = payload.find("messages"); batch != payload.end() && batch->is_array() && !batch->empty()) {
          for(auto const& message : *batch) {
            auto emitted = message;
            strip_cache_envelope(config, emitted);
            if(auto error = read_completion_message(replay, emitted)) return request_ir_failure(*error);
            messages.push_back(std::move(emitted));
          }
        } else if(auto message = payload.find("message"); message != payload.end()) {
          auto emitted = *message;
          strip_cache_envelope(config, emitted);
          if(auto error = read_completion_message(replay, emitted)) return request_ir_failure(*error);
          messages.push_back(std::move(emitted));
        } else return unsupported_request("completion replay envelope");
        auto matched = replay.matches_result(m.parts);
        if(auto* error = std::get_if<ir::Error>(&matched)) return request_ir_failure(*error);
        if(!std::get<0>(matched)) return unsupported_request("completion replay semantics");
        continue;
      }
      ir::Json blocks = ir::Json::array(), calls = ir::Json::array();
      for(auto const& p : m.parts) {
        if(auto* text = std::get_if<ir::Text>(&p)) {
          if(!text->text.empty()) blocks.push_back({{"type", "text"}, {"text", text->text}});
        } else if(auto* call = std::get_if<ir::ToolCall>(&p)) {
          auto encoded = call_wire(*call);
          if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
          calls.push_back(std::move(std::get<0>(encoded)));
        } else return unsupported_request("completion part without native replay");
      }
      ir::Json content = blocks;
      if(role != "user") {
        if(blocks.empty()) content = "";
        else if(blocks.size() == 1) content = blocks[0]["text"];
      }
      if(!messages.empty() && messages.back()["role"] == role && role == "user" && content.is_array() && messages.back()["content"].is_array()) {
        for(auto& b : content) messages.back()["content"].push_back(std::move(b));
      } else if(!messages.empty() && messages.back()["role"] == role && role == "system" && content.is_string() && messages.back()["content"].is_string()) {
        auto& left = messages.back()["content"].get_ref<std::string&>();
        auto right = content.get<std::string>();
        bool frozen_seam = messages.size() == 1 && lane.seam && lane.seam->kind == SpliceKind::string;
        bool is_blank = blank(left) && (!frozen_seam || !lane.seam->nonblank);
        bool is_empty = left.empty() && (!frozen_seam || (lane.seam->frozen.empty() && !lane.seam->trailing));
        if(!is_blank && !blank(right)) {
          if(frozen_seam) lane.seam->trailing.reset();
          left.erase(left.find_last_not_of(" \t\r\n\v\f") + 1);
          right.erase(0, right.find_first_not_of(" \t\r\n\v\f"));
          left += "\n\n";
          left += right;
        } else if(is_empty) left = std::move(right);
      } else {
        ir::Json message = {{"role", role}, {"content", std::move(content)}};
        if(!calls.empty()) message["tool_calls"] = std::move(calls);
        messages.push_back(std::move(message));
      }
    }
    return {};
  }
  static ShapeStatus freeze_projection(ProjectionState& state, WireStorage& storage) {
    // Keep the last leading system item amendable; its existing content is
    // still held as a sealed seam, independent from the rest of the messages.
    if(auto error = state.head.freeze(storage, true, true)) return error;
    auto const& tail = state.messages.tail;
    bool seam = !tail.empty() && (tail.back().at("role") == "user" || tail.back().at("role") == "system");
    return state.messages.freeze(storage, seam, true);
  }
  static auto projection_splices(ProjectionState&& state) {
    auto splice = std::move(state.messages).take_splice("messages");
    if(!state.head.empty()) splice.head.emplace(std::move(state.head).take_head());
    return std::array{std::move(splice)};
  }
  static ShapeStatus append_instructions(EndpointConfig const& config, WireArray& head, std::string const& instructions) {
    if(instructions.empty()) return {};
    if(!root_instructions_enabled(config)) return unsupported_request("completion request instructions policy");
    if(head.empty()) {
      head.tail.push_back({{"role", "system"}, {"content", instructions}});
      return {};
    }
    auto& content = head.tail.back().at("content");
    if(content.is_array()) {
      content.push_back({{"type", "text"}, {"text", instructions}});
      return {};
    }
    if(!content.is_string()) return invalid_shape_request("completion instruction head content");
    auto& text = content.get_ref<std::string&>();
    // The portable root-instruction codec preserves trailing whitespace. A
    // frozen string seam's trailing chunk must precede this request's suffix.
    bool existing = !text.empty();
    if(head.tail.size() == 1 && head.seam) {
      auto& seam = *head.seam;
      existing = existing || !seam.frozen.empty() || seam.trailing.has_value();
      if(seam.trailing) {
        if(!text.empty()) return invalid_shape_request("completion instruction seam order");
        seam.frozen.push_back(std::move(*seam.trailing));
        seam.trailing.reset();
      }
    }
    if(existing) text += "\n\n";
    text += instructions;
    return {};
  }
  static ShapeResult<ir::Json> projection_payload(EndpointConfig const& config, ir::Request const& r, ProjectionState& state) {
    if(r.policy.thinking_budget_tokens) return unsupported_request("completion thinking budget");
    auto& messages = state.messages.tail;
    if(state.head.empty() && state.messages.empty()) messages.push_back({{"role", "user"}, {"content", "Continue."}});
    if(auto error = append_instructions(config, state.head, r.request_instructions)) return std::move(*error);
    // The contiguous codec has no pinned chunks; otherwise the independent
    // head travels as a splice and the chronological body stays untouched.
    if(!state.head.sealed() && !state.messages.sealed()) {
      auto head = std::move(state.head.tail);
      for(auto& message : messages) head.push_back(std::move(message));
      messages = std::move(head);
      state.head.tail = ir::Json::array();
    }
    ir::Json body = {{"model", config.model_id}, {"messages", std::move(state.messages.tail)}, {"max_tokens", r.policy.max_output_tokens}};
    if(allows_temperature(config, r.policy)) body["temperature"] = *r.policy.temperature;
    if(r.policy.thinking_level && *r.policy.thinking_level != ir::Thinking::off) {
      auto effort = thinking_wire(*r.policy.thinking_level);
      if(auto* error = std::get_if<Failure>(&effort)) return std::move(*error);
      body["reasoning_effort"] = std::get<0>(effort);
    } else if(r.policy.thinking_level == ir::Thinking::off && sampling_policy(config) == SamplingPolicy::requires_no_reasoning)
      body["reasoning_effort"] = "none";
    if(!ir::tool_definitions(r.tools).empty()) {
      body["tools"] = ir::Json::array();
      for(auto const& tool : ir::tool_definitions(r.tools))
        body["tools"].push_back(
            {{"type", "function"}, {"function", {{"name", tool.name}, {"description", tool.description}, {"parameters", tool.input_schema}}}});
      if(r.policy.tool_choice != "omit") body["tool_choice"] = r.policy.tool_choice;
    }
    return body;
  }
  static ShapeStatus finalize_generation(EndpointConfig const& config, ir::Request const& request, ir::Json& payload) {
    return apply_cache_affinity(config, request, payload);
  }
  static http::Request prepare_http(EndpointConfig const& config, ir::Json& body, bool streaming) {
    auto url = trim_slash(config.base_url);
    if(!url.ends_with("/chat/completions")) url += "/chat/completions";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    if(streaming) {
      body["stream"] = true;
      body["stream_options"] = {{"include_usage", true}};
      headers.push_back({"Accept", "text/event-stream"});
    }
    return {"POST", std::move(url), std::move(headers), std::nullopt, streaming ? http::Framing::auto_sse : http::Framing::bytes};
  }
  static ShapeResult<http::Request> encode(EndpointConfig const& config, ir::Request const& r, bool streaming) {
    ProjectionState state;
    if(auto error = append_projection(config, state, *r.messages)) return std::move(*error);
    auto body_result = projection_payload(config, r, state);
    if(auto* error = std::get_if<Failure>(&body_result)) return std::move(*error);
    auto body = std::move(std::get<0>(body_result));
    if(auto error = finalize_generation(config, r, body)) return std::move(*error);
    auto request = prepare_http(config, body, streaming);
    auto encoded = dump_wire(body);
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    request.body = std::move(std::get<0>(encoded));
    return request;
  }
  using StreamDecoder = CompletionDecoder;
  static Observation decode(EndpointConfig const& config, ir::Json value, std::string message_id) {
    return StreamDecoder::decode(config, std::move(value), std::move(message_id));
  }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
  using namespace pal::native_v1::model;
  using namespace pal::native_v1::model::shapes;
  static const ModuleV1 descriptor{module_abi, sizeof(ModuleV1), CompletionConverter::shape, create_service<CompletionConverter>, destroy_service};
  return &descriptor;
}

extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ReplayRepairV1 const* pal_model_replay_repair_v1() noexcept {
  using namespace pal::native_v1::model;
  using namespace pal::native_v1::model::shapes;
  static const ReplayRepairV1 descriptor{replay_repair_abi, sizeof(ReplayRepairV1), CompletionConverter::shape,
                                         [](pal::native_v1::ir::Replay source, std::vector<std::string> ids) noexcept -> ReplayRepairResult {
                                           if(source.shape.value != CompletionConverter::shape) return {};
                                           return repair::completion(std::move(source), ids);
                                         }};
  return &descriptor;
}
