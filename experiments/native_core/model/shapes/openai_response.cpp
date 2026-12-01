#include "responses_decoder.hpp"
#include "tool_wire.hpp"

namespace pal::native_v1::model::shapes {
struct ResponsesConverter {
  static constexpr char const* shape = "openai_response";
  static constexpr SemanticFeatures features{true, true};
  static bool conditional_schema(ir::Json const& schema) {
    if(!schema.is_object()) return false;
    if(schema.contains("if") || schema.contains("then") || schema.contains("else")) return true;
    for(auto it = schema.begin(); it != schema.end(); ++it) {
      auto const& key = it.key();
      auto const& value = *it;
      if(key == "properties" || key == "patternProperties" || key == "$defs" || key == "definitions" || key == "dependentSchemas" || key == "dependencies") {
        if(value.is_object())
          for(auto const& child : value)
            if(conditional_schema(child)) return true;
      } else if(key == "items" || key == "additionalItems" || key == "additionalProperties" || key == "unevaluatedProperties" || key == "unevaluatedItems" ||
                key == "contains" || key == "propertyNames" || key == "not" || key == "contentSchema" || key == "allOf" || key == "anyOf" || key == "oneOf" ||
                key == "prefixItems") {
        if(value.is_array()) {
          for(auto const& child : value)
            if(conditional_schema(child)) return true;
        } else if(conditional_schema(value)) return true;
      }
    }
    return false;
  }
  struct ProjectionState {
    WireArray input;
  };
  static void append_projection(EndpointConfig const&, ProjectionState& state, std::vector<ir::Message> const& batch) {
    auto& input = state.input.tail;
    for(auto const& message : batch) {
      auto text = message_text(message);
      if(message.replay) {
        auto const& payload = message.replay->payload;
        if(!payload.is_object() || payload.size() != 1 || !payload.contains("output") || !payload.at("output").is_array())
          throw Unsupported("responses replay envelope");
        SemanticDraftCore replay(message.message_id);
        for(auto const& item : payload.at("output")) {
          (void)legacy_ir_value(read_response_item(replay, item, input.size(), false));
          input.push_back(item);
        }
        if(!legacy_ir_value(replay.matches_result(message.parts))) throw Unsupported("responses replay semantics");
        continue;
      }
      if(message.role == ir::Role::assistant) {
        if(!text.empty())
          input.push_back({{"type", "message"}, {"role", "assistant"}, {"content", ir::Json::array({{{"type", "output_text"}, {"text", std::move(text)}}})}});
        for(auto const& part : message.parts)
          if(auto* call = std::get_if<ir::ToolCall>(&part))
            input.push_back({{"type", "function_call"}, {"call_id", call->call_id}, {"name", call->name}, {"arguments", argument_string(call->arguments)}});
      } else if(message.role == ir::Role::tool) {
        for(auto const& part : message.parts) {
          auto const& result = std::get<ir::ToolResult>(part);
          input.push_back({{"type", "function_call_output"},
                           {"call_id", result.call_id},
                           {"output", ir::Json::array({{{"type", "input_text"}, {"text", result.content}}})}});
        }
      } else if(message.role == ir::Role::system || message.role == ir::Role::developer) {
        if(!text.empty())
          input.push_back({{"role", message.role == ir::Role::system ? "system" : "developer"},
                           {"content", ir::Json::array({{{"type", "input_text"}, {"text", std::move(text)}}})}});
      } else {
        ir::Json content = ir::Json::array();
        for(auto const& part : message.parts) {
          auto const& text = std::get<ir::Text>(part).text;
          if(!text.empty()) content.push_back({{"type", "input_text"}, {"text", text}});
        }
        if(!content.empty()) input.push_back({{"role", "user"}, {"content", std::move(content)}});
      }
    }
  }
  static void freeze_projection(ProjectionState& state, WireStorage& storage) { state.input.freeze(storage); }
  static auto projection_splices(ProjectionState const& state) { return std::array{state.input.splice("input")}; }
  static ir::Json projection_payload(EndpointConfig const& config, ir::Request const& request, ProjectionState& state) {
    auto& input = state.input.tail;
    if(state.input.empty()) input.push_back({{"role", "user"}, {"content", "Continue."}});
    ir::Json body = {{"model", config.model_id},
                     {"input", std::move(state.input.tail)},
                     {"max_output_tokens", request.policy.max_output_tokens},
                     {"store", false},
                     {"include", ir::Json::array({"reasoning.encrypted_content"})}};
    if(request.policy.thinking_budget_tokens) throw Unsupported("responses thinking budget");
    if(request.policy.temperature) body["temperature"] = *request.policy.temperature;
    if(request.policy.thinking_level && *request.policy.thinking_level != ir::Thinking::off)
      body["reasoning"] = {{"effort", thinking_wire(*request.policy.thinking_level)}};
    if(!request.tools.empty()) {
      body["tools"] = ir::Json::array();
      for(auto const& tool : request.tools) {
        ir::Json definition = {{"type", "function"}, {"name", tool.name}, {"description", tool.description}, {"parameters", tool.input_schema}};
        if(conditional_schema(tool.input_schema)) definition["strict"] = false;
        body["tools"].push_back(std::move(definition));
      }
      if(request.policy.tool_choice != "omit") body["tool_choice"] = request.policy.tool_choice;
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
    if(!url.ends_with("/responses")) url += "/responses";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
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
    ir::Json body = {{"model", wire.at("model")}, {"input", std::move(wire.at("input"))}};
    for(auto key : {"tools", "tool_choice", "reasoning"})
      if(wire.contains(key)) body[key] = std::move(wire.at(key));
    auto url = trim_slash(config.base_url);
    if(!url.ends_with("/responses")) url += "/responses";
    url += "/input_tokens";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    return {"POST", std::move(url), std::move(headers), body.dump()};
  }
  static CountResult decode_count(ir::Json value) noexcept { return decode_count_value(std::move(value), "input_tokens"); }
  using StreamDecoder = ResponsesDecoder;
  static Observation decode(EndpointConfig const& config, ir::Json value, std::string id) {
    return StreamDecoder::decode(config, std::move(value), std::move(id));
  }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
  using namespace pal::native_v1::model;
  using namespace pal::native_v1::model::shapes;
  static const ModuleV1 descriptor{module_abi, sizeof(ModuleV1), ResponsesConverter::shape, create_service<ResponsesConverter>, destroy_service};
  return &descriptor;
}
