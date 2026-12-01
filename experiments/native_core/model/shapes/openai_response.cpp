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
  static ShapeStatus append_projection(EndpointConfig const&, ProjectionState& state, std::vector<ir::Message> const& batch) {
    auto& input = state.input.tail;
    for(auto const& message : batch) {
      auto text = message_text(message);
      if(message.replay) {
        auto const& payload = message.replay->payload;
        if(!payload.is_object() || payload.size() != 1 || !payload.contains("output") || !payload.at("output").is_array())
          return unsupported_request("responses replay envelope");
        SemanticDraftCore replay(message.message_id);
        for(auto const& item : payload.at("output")) {
          auto decoded = read_response_item(replay, item, input.size(), false);
          if(auto* error = std::get_if<ir::Error>(&decoded)) return request_ir_failure(*error);
          input.push_back(item);
        }
        auto matched = replay.matches_result(message.parts);
        if(auto* error = std::get_if<ir::Error>(&matched)) return request_ir_failure(*error);
        if(!std::get<0>(matched)) return unsupported_request("responses replay semantics");
        continue;
      }
      if(message.role == ir::Role::assistant) {
        if(!text.empty())
          input.push_back({{"type", "message"}, {"role", "assistant"}, {"content", ir::Json::array({{{"type", "output_text"}, {"text", std::move(text)}}})}});
        for(auto const& part : message.parts)
          if(auto* call = std::get_if<ir::ToolCall>(&part)) {
            auto arguments = argument_string(call->arguments);
            if(auto* error = std::get_if<Failure>(&arguments)) return std::move(*error);
            input.push_back({{"type", "function_call"}, {"call_id", call->call_id}, {"name", call->name}, {"arguments", std::move(std::get<0>(arguments))}});
          }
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
    return {};
  }
  static ShapeStatus freeze_projection(ProjectionState& state, WireStorage& storage) { return state.input.freeze(storage); }
  static auto projection_splices(ProjectionState&& state) { return std::array{std::move(state.input).take_splice("input")}; }
  static ShapeResult<ir::Json> projection_payload(EndpointConfig const& config, ir::Request const& request, ProjectionState& state) {
    auto& input = state.input.tail;
    if(state.input.empty()) input.push_back({{"role", "user"}, {"content", "Continue."}});
    ir::Json body = {{"model", config.model_id},
                     {"input", std::move(state.input.tail)},
                     {"max_output_tokens", request.policy.max_output_tokens},
                     {"store", false},
                     {"include", ir::Json::array({"reasoning.encrypted_content"})}};
    if(request.policy.thinking_budget_tokens) return unsupported_request("responses thinking budget");
    if(request.policy.temperature) body["temperature"] = *request.policy.temperature;
    if(request.policy.thinking_level && *request.policy.thinking_level != ir::Thinking::off) {
      auto effort = thinking_wire(*request.policy.thinking_level);
      if(auto* error = std::get_if<Failure>(&effort)) return std::move(*error);
      body["reasoning"] = {{"effort", std::get<0>(effort)}};
    }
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
  static ShapeResult<ir::Json> payload(EndpointConfig const& config, ir::Request const& request) {
    ProjectionState state;
    if(auto error = append_projection(config, state, *request.messages)) return std::move(*error);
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
  static ShapeResult<http::Request> encode(EndpointConfig const& config, ir::Request const& request, bool streaming) {
    auto body_result = payload(config, request);
    if(auto* error = std::get_if<Failure>(&body_result)) return std::move(*error);
    auto body = std::move(std::get<0>(body_result));
    auto lower = prepare_http(config, body, streaming);
    auto encoded = dump_wire(body);
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    lower.body = std::move(std::get<0>(encoded));
    return lower;
  }
  static ShapeResult<http::Request> encode_count(EndpointConfig const& config, ir::Request const& request) {
    auto wire_result = payload(config, request);
    if(auto* error = std::get_if<Failure>(&wire_result)) return std::move(*error);
    auto wire = std::move(std::get<0>(wire_result));
    ir::Json body = {{"model", wire.at("model")}, {"input", std::move(wire.at("input"))}};
    for(auto key : {"tools", "tool_choice", "reasoning"})
      if(wire.contains(key)) body[key] = std::move(wire.at(key));
    auto url = trim_slash(config.base_url);
    if(!url.ends_with("/responses")) url += "/responses";
    url += "/input_tokens";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    auto encoded = dump_wire(body);
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    return http::Request{"POST", std::move(url), std::move(headers), std::move(std::get<0>(encoded))};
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
