#include "replay_repair.hpp"
#include "gemini_decoder.hpp"
#include "tool_wire.hpp"

namespace pal::native_v1::model::shapes {
struct GeminiConverter {
  static constexpr char const* shape = "gemini_interactions";
  static constexpr SemanticFeatures features{true, true, false, true};
  static bool validate_model_option(std::string_view key, ir::Json const& value) {
    return (key == "store" && value.is_boolean()) || generation_option(key, value, true);
  }
  struct ProjectionState {
    WireArray steps;
    WireString system;
  };
  static ShapeStatus append_projection(EndpointConfig const&, ProjectionState& state, ir::MessageRange batch) {
    auto& steps = state.steps.tail;
    for(auto const& message : batch) {
      bool head = message.role == ir::Role::system || (message.role == ir::Role::developer && message.prompt_region != ir::Region::active_dynamic);
      if(head && state.steps.empty()) {
        state.system.append(message_text(message));
      } else if(message.replay) {
        auto const& replay = message.replay->payload;
        if(!replay.is_object() || replay.size() != 1 || !replay.contains("steps") || !replay.at("steps").is_array())
          return unsupported_request("interaction replay envelope");
        SemanticDraftCore semantic(message.message_id);
        for(auto const& step : replay.at("steps")) {
          auto decoded = read_gemini_step(semantic, step, steps.size(), false);
          if(auto* error = std::get_if<ir::Error>(&decoded)) return request_ir_failure(*error);
          steps.push_back(step);
        }
        auto matched = semantic.matches_result(message.parts);
        if(auto* error = std::get_if<ir::Error>(&matched)) return request_ir_failure(*error);
        if(!std::get<0>(matched)) return unsupported_request("interaction replay semantics");
      } else if(message.role == ir::Role::assistant) {
        for(auto const& part : message.parts) {
          if(auto* text = std::get_if<ir::Text>(&part))
            steps.push_back({{"type", "model_output"}, {"content", ir::Json::array({{{"type", "text"}, {"text", text->text}}})}});
          else if(auto* call = std::get_if<ir::ToolCall>(&part))
            steps.push_back({{"type", "function_call"}, {"id", call->call_id}, {"name", call->name}, {"arguments", call->arguments}});
          else return unsupported_request("interaction part without native replay");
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
    return {};
  }
  static ShapeStatus freeze_projection(ProjectionState& state, WireStorage& storage) {
    if(auto error = state.steps.freeze(storage)) return error;
    return state.system.freeze(storage);
  }
  static auto projection_splices(ProjectionState&& state) {
    return std::array{std::move(state.steps).take_splice("input"), std::move(state.system).take_splice("system_instruction")};
  }
  static ShapeResult<ir::Json> projection_payload(EndpointConfig const& config, ir::Request const& request, ProjectionState& state) {
    ir::Json generation = {{"max_output_tokens", request.policy.max_output_tokens}};
    if(request.policy.thinking_budget_tokens) return unsupported_request("interaction thinking budget");
    bool thinking = request.policy.thinking_level && *request.policy.thinking_level != ir::Thinking::off;
    if(thinking) {
      auto effort = thinking_wire(*request.policy.thinking_level);
      if(auto* error = std::get_if<Failure>(&effort)) return std::move(*error);
      generation["thinking_level"] = std::get<0>(effort);
    }
    if(allows_temperature(config, request.policy, true)) generation["temperature"] = *request.policy.temperature;
    if(!ir::tool_definitions(request.tools).empty() && request.policy.tool_choice != "omit")
      generation["tool_choice"] = request.policy.tool_choice == "required" ? "any" : request.policy.tool_choice;
    // The endpoint declares its store policy. This converter does full replay
    // and does not claim parent-prefix authority.
    ir::Json body = {{"model", config.model_id},
                     {"input", std::move(state.steps.tail)},
                     {"generation_config", std::move(generation)},
                     {"store", model_boolean(config, "store", true)}};
    if(!request.request_instructions.empty()) {
      if(!root_instructions_enabled(config)) return unsupported_request("interaction request instructions policy");
      state.system.append(request.request_instructions);
    }
    if(!state.system.empty()) body["system_instruction"] = std::move(state.system.tail);
    if(!ir::tool_definitions(request.tools).empty()) {
      body["tools"] = ir::Json::array();
      for(auto const& tool : ir::tool_definitions(request.tools))
        body["tools"].push_back({{"type", "function"}, {"name", tool.name}, {"description", tool.description}, {"parameters", tool.input_schema}});
    }
    return body;
  }
  static ShapeResult<ir::Json> payload(EndpointConfig const& config, ir::Request const& request) {
    return compose_projection<GeminiConverter>(config, request);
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
  static ShapeResult<http::Request> encode_count(EndpointConfig const& config, ir::Request const& request, CountMode mode) {
    if(mode != CountMode::generation) return unsupported_request("interaction compact-source count");
    auto wire_result = payload(config, request);
    if(auto* error = std::get_if<Failure>(&wire_result)) return std::move(*error);
    auto wire = std::move(std::get<0>(wire_result));
    ir::Json contents = ir::Json::array();
    for(auto const& step : wire.at("input")) {
      auto kind = step.at("type").get<std::string>();
      ir::Json parts = ir::Json::array();
      std::string role;
      auto exact_fields = [&](std::initializer_list<std::string_view> fields) -> ShapeStatus {
        for(auto it = step.begin(); it != step.end(); ++it)
          if(it.key() != "type" && it.key() != "signature" && std::find(fields.begin(), fields.end(), it.key()) == fields.end())
            return unsupported_request("interaction count cannot project step field");
        return {};
      };
      if(kind == "model_output" || kind == "user_input") {
        if(auto error = exact_fields({"content"})) return std::move(*error);
        role = kind == "model_output" ? "model" : "user";
        if(!step.contains("content") || !step.at("content").is_array()) return unsupported_request("interaction count content");
        for(auto const& part : step.at("content")) {
          if(!part.is_object() || part.size() != 2 || !part.contains("type") || part.at("type") != "text" || !part.contains("text") ||
             !part.at("text").is_string())
            return unsupported_request("interaction count content");
          parts.push_back({{"text", part.at("text")}});
        }
      } else if(kind == "function_call") {
        if(auto error = exact_fields({"id", "name", "arguments"})) return std::move(*error);
        role = "model";
        auto parsed = gemini_call(step);
        if(auto* error = std::get_if<ir::Error>(&parsed)) return request_ir_failure(*error);
        auto call = std::move(std::get<0>(parsed));
        parts.push_back({{"functionCall", {{"id", call.call_id}, {"name", call.name}, {"args", call.arguments}}}});
      } else if(kind == "function_result") {
        if(auto error = exact_fields({"call_id", "name", "result", "is_error"})) return std::move(*error);
        role = "user";
        auto const& values = step.at("result");
        if(!values.is_array() || values.size() != 1 || values[0].size() != 2 || values[0].at("type") != "text")
          return unsupported_request("interaction count result");
        auto key = step.at("is_error").get<bool>() ? "error" : "output";
        parts.push_back({{"functionResponse", {{"id", step.at("call_id")}, {"name", step.at("name")}, {"response", {{key, values[0].at("text")}}}}}});
      } else return unsupported_request("interaction count step");
      if(step.contains("signature")) {
        if(parts.empty()) return unsupported_request("interaction count signature without part");
        parts[0]["thoughtSignature"] = step.at("signature");
      }
      contents.push_back({{"role", std::move(role)}, {"parts", std::move(parts)}});
    }
    if(config.model_id.empty() || config.model_id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
      return unsupported_request("interaction count model path");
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
      else return unsupported_request("interaction count tool choice");
      generate["toolConfig"] = {{"functionCallingConfig", {{"mode", std::move(mode)}}}};
    }
    auto url = trim_slash(config.base_url);
    if(url.ends_with("/interactions")) url.erase(url.size() - std::string_view("/interactions").size());
    url += "/" + model + ":countTokens";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    headers.push_back({"api-revision", "2026-05-20"});
    auto encoded = dump_wire(ir::Json{{"generateContentRequest", std::move(generate)}});
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    return http::Request{"POST", std::move(url), std::move(headers), std::move(std::get<0>(encoded))};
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

extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ReplayRepairV1 const* pal_model_replay_repair_v1() noexcept {
  using namespace pal::native_v1::model;
  using namespace pal::native_v1::model::shapes;
  static const ReplayRepairV1 descriptor{replay_repair_abi, sizeof(ReplayRepairV1), GeminiConverter::shape,
                                         [](pal::native_v1::ir::Replay source, std::vector<std::string> ids) noexcept -> ReplayRepairResult {
                                           if(source.shape.value != GeminiConverter::shape) return {};
                                           return repair::sequence(std::move(source), ids, "steps", "function_call", "id");
                                         }};
  return &descriptor;
}
