#include "gemini_decoder.hpp"
#include "tool_wire.hpp"

namespace pal::native_v1::model::shapes {
struct GeminiConverter {
  static constexpr char const* shape = "gemini_interactions";
  static constexpr SemanticFeatures features{true, true};
  struct ProjectionState {
    WireArray steps;
    WireString system;
  };
  static void append_projection(EndpointConfig const&, ProjectionState& state, std::vector<ir::Message> const& batch) {
    auto& steps = state.steps.tail;
    for(auto const& message : batch) {
      bool head = message.role == ir::Role::system || (message.role == ir::Role::developer && message.prompt_region != ir::Region::active_dynamic);
      if(head && state.steps.empty()) {
        state.system.append(message_text(message));
      } else if(message.replay) {
        auto const& replay = message.replay->payload;
        if(!replay.is_object() || replay.size() != 1 || !replay.contains("steps") || !replay.at("steps").is_array())
          throw Unsupported("interaction replay envelope");
        SemanticDraftCore semantic(message.message_id);
        for(auto const& step : replay.at("steps")) {
          (void)legacy_ir_value(read_gemini_step(semantic, step, steps.size(), false));
          steps.push_back(step);
        }
        if(!legacy_ir_value(semantic.matches_result(message.parts))) throw Unsupported("interaction replay semantics");
      } else if(message.role == ir::Role::assistant) {
        for(auto const& part : message.parts) {
          if(auto* text = std::get_if<ir::Text>(&part))
            steps.push_back({{"type", "model_output"}, {"content", ir::Json::array({{{"type", "text"}, {"text", text->text}}})}});
          else if(auto* call = std::get_if<ir::ToolCall>(&part))
            steps.push_back({{"type", "function_call"}, {"id", call->call_id}, {"name", call->name}, {"arguments", call->arguments}});
          else throw Unsupported("interaction part without native replay");
        }
      } else if(message.role == ir::Role::tool) {
        for(auto const& part : message.parts) {
          auto const& result = std::get<ir::ToolResult>(part);
          steps.push_back({{"type", "function_result"},
                           {"call_id", result.call_id},
                           {"name", result.name},
                           {"result", ir::Json::array({{{"type", "text"}, {"text", result.content}}})},
                           {"is_error", !result.ok}});
        }
      } else {
        ir::Json content = ir::Json::array();
        for(auto const& part : message.parts) content.push_back({{"type", "text"}, {"text", std::get<ir::Text>(part).text}});
        steps.push_back({{"type", "user_input"}, {"content", std::move(content)}});
      }
    }
  }
  static void freeze_projection(ProjectionState& state, WireStorage& storage) {
    state.steps.freeze(storage);
    state.system.freeze(storage);
  }
  static auto projection_splices(ProjectionState const& state) { return std::array{state.steps.splice("input"), state.system.splice("system_instruction")}; }
  static ir::Json projection_payload(EndpointConfig const& config, ir::Request const& request, ProjectionState& state) {
    ir::Json generation = {{"max_output_tokens", request.policy.max_output_tokens}};
    if(request.policy.thinking_budget_tokens) throw Unsupported("interaction thinking budget");
    bool thinking = request.policy.thinking_level && *request.policy.thinking_level != ir::Thinking::off;
    if(thinking) generation["thinking_level"] = thinking_wire(*request.policy.thinking_level);
    if(request.policy.temperature && !thinking) generation["temperature"] = *request.policy.temperature;
    if(!request.tools.empty() && request.policy.tool_choice != "omit")
      generation["tool_choice"] = request.policy.tool_choice == "required" ? "any" : request.policy.tool_choice;
    // Preserve the existing codec's default store policy; this bounded
    // converter does full replay and does not claim parent-prefix authority.
    ir::Json body = {{"model", config.model_id}, {"input", std::move(state.steps.tail)}, {"generation_config", std::move(generation)}, {"store", true}};
    if(!state.system.empty()) body["system_instruction"] = std::move(state.system.tail);
    if(!request.tools.empty()) {
      body["tools"] = ir::Json::array();
      for(auto const& tool : request.tools)
        body["tools"].push_back({{"type", "function"}, {"name", tool.name}, {"description", tool.description}, {"parameters", tool.input_schema}});
    }
    return body;
  }
  static ir::Json payload(EndpointConfig const& config, ir::Request const& request) {
    ProjectionState state;
    append_projection(config, state, *request.messages);
    return projection_payload(config, request, state);
  }
  static http::Request prepare_http(EndpointConfig const& config, ir::Json& body, bool streaming) {
    auto url = trim_slash(config.base_url);
    if(!url.ends_with("/interactions")) url += "/interactions";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    headers.push_back({"api-revision", "2026-05-20"});
    if(streaming) {
      body["stream"] = true;
      headers.push_back({"Accept", "text/event-stream"});
    }
    return {"POST", std::move(url), std::move(headers), std::nullopt, streaming ? http::Framing::auto_sse : http::Framing::bytes};
  }
  static http::Request encode(EndpointConfig const& config, ir::Request const& request, bool streaming) {
    auto body = payload(config, request);
    auto lower = prepare_http(config, body, streaming);
    lower.body = body.dump();
    return lower;
  }
  static http::Request encode_count(EndpointConfig const& config, ir::Request const& request) {
    auto wire = payload(config, request);
    ir::Json contents = ir::Json::array();
    for(auto const& step : wire.at("input")) {
      auto kind = step.at("type").get<std::string>();
      ir::Json parts = ir::Json::array();
      std::string role;
      auto exact_fields = [&](std::initializer_list<std::string_view> fields) {
        for(auto it = step.begin(); it != step.end(); ++it)
          if(it.key() != "type" && it.key() != "signature" && std::find(fields.begin(), fields.end(), it.key()) == fields.end())
            throw Unsupported("interaction count cannot project step field");
      };
      if(kind == "model_output" || kind == "user_input") {
        exact_fields({"content"});
        role = kind == "model_output" ? "model" : "user";
        for(auto const& part : step.at("content")) {
          if(part.size() != 2 || part.at("type") != "text") throw Unsupported("interaction count content");
          parts.push_back({{"text", part.at("text")}});
        }
      } else if(kind == "function_call") {
        exact_fields({"id", "name", "arguments"});
        role = "model";
        auto call = legacy_ir_value(gemini_call(step));
        parts.push_back({{"functionCall", {{"id", call.call_id}, {"name", call.name}, {"args", call.arguments}}}});
      } else if(kind == "function_result") {
        exact_fields({"call_id", "name", "result", "is_error"});
        role = "user";
        auto const& values = step.at("result");
        if(!values.is_array() || values.size() != 1 || values[0].size() != 2 || values[0].at("type") != "text") throw Unsupported("interaction count result");
        auto key = step.at("is_error").get<bool>() ? "error" : "output";
        parts.push_back({{"functionResponse", {{"id", step.at("call_id")}, {"name", step.at("name")}, {"response", {{key, values[0].at("text")}}}}}});
      } else throw Unsupported("interaction count step");
      if(step.contains("signature")) {
        if(parts.empty()) throw Unsupported("interaction count signature without part");
        parts[0]["thoughtSignature"] = step.at("signature");
      }
      contents.push_back({{"role", std::move(role)}, {"parts", std::move(parts)}});
    }
    if(config.model_id.empty() || config.model_id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
      throw Unsupported("interaction count model path");
    auto model = "models/" + config.model_id;
    ir::Json generate = {{"model", model}, {"contents", std::move(contents)}};
    if(wire.contains("system_instruction") && !wire.at("system_instruction").get_ref<std::string const&>().empty())
      generate["systemInstruction"] = {{"parts", ir::Json::array({{{"text", std::move(wire.at("system_instruction"))}}})}};
    if(wire.contains("tools")) {
      ir::Json declarations = ir::Json::array();
      for(auto const& tool : wire.at("tools"))
        declarations.push_back({{"name", tool.at("name")}, {"description", tool.at("description")}, {"parametersJsonSchema", tool.at("parameters")}});
      generate["tools"] = ir::Json::array({{{"functionDeclarations", std::move(declarations)}}});
    }
    if(wire.at("generation_config").contains("tool_choice")) {
      auto mode = wire.at("generation_config").at("tool_choice").get<std::string>();
      if(mode == "any") mode = "ANY";
      else if(mode == "auto") mode = "AUTO";
      else if(mode == "none") mode = "NONE";
      else throw Unsupported("interaction count tool choice");
      generate["toolConfig"] = {{"functionCallingConfig", {{"mode", std::move(mode)}}}};
    }
    auto url = trim_slash(config.base_url);
    if(url.ends_with("/interactions")) url.erase(url.size() - std::string_view("/interactions").size());
    url += "/" + model + ":countTokens";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    headers.push_back({"api-revision", "2026-05-20"});
    return {"POST", std::move(url), std::move(headers), ir::Json({{"generateContentRequest", std::move(generate)}}).dump()};
  }
  static CountResult decode_count(ir::Json value) noexcept { return decode_count_value(std::move(value), "totalTokens"); }
  using StreamDecoder = GeminiDecoder;
  static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
    return StreamDecoder::decode(config, std::move(value), std::move(id));
  }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
  using namespace pal::native_v1::model;
  using namespace pal::native_v1::model::shapes;
  static const ModuleV1 descriptor{module_abi, sizeof(ModuleV1), GeminiConverter::shape, create_service<GeminiConverter>, destroy_service};
  return &descriptor;
}
