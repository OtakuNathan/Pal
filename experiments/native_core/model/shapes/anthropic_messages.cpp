#include "tool_wire.hpp"
#include "anthropic_decoder.hpp"
namespace pal::native_v1::model::shapes {
struct AnthropicConverter {
  static constexpr char const* shape = "anthropic_messages";
  static constexpr SemanticFeatures features{true, true};

  struct ProjectionState {
    WireArray messages, system;
  };
  static void append_projection(EndpointConfig const&, ProjectionState& state, std::vector<ir::Message> const& batch) {
    auto& messages = state.messages.tail;
    auto& system = state.system.tail;
    for(auto const& m : batch) {
      ir::Json blocks = ir::Json::array();
      auto text = message_text(m);
      if(state.messages.empty() && (m.role == ir::Role::system || (m.role == ir::Role::developer && m.prompt_region != ir::Region::active_dynamic))) {
        if(!text.empty()) system.push_back({{"type", "text"}, {"text", std::move(text)}});
        continue;
      }
      std::string role = m.role == ir::Role::assistant ? "assistant" : "user";
      if(m.replay) {
        auto const& payload = m.replay->payload;
        if(!payload.is_object() || payload.size() != 1 || !payload.contains("content") || !payload.at("content").is_array())
          throw Unsupported("messages replay envelope");
        blocks = payload.at("content");
        SemanticDraftCore replay(m.message_id);
        for(std::size_t i = 0; i < blocks.size(); ++i) (void)legacy_ir_value(read_anthropic_block(replay, blocks[i], i, false));
        if(!legacy_ir_value(replay.matches_result(m.parts))) throw Unsupported("messages replay semantics");
      } else if(role == "assistant") {
        if(!text.empty()) blocks.push_back({{"type", "text"}, {"text", std::move(text)}});
        for(auto const& part : m.parts)
          if(auto* call = std::get_if<ir::ToolCall>(&part))
            blocks.push_back({{"type", "tool_use"}, {"id", call->call_id}, {"name", call->name}, {"input", call->arguments}});
      } else if(m.role == ir::Role::tool) {
        for(auto const& part : m.parts) {
          auto const& result = std::get<ir::ToolResult>(part);
          blocks.push_back({{"type", "tool_result"}, {"tool_use_id", result.call_id}, {"content", result.content}, {"is_error", !result.ok}});
        }
      } else {
        for(auto const& part : m.parts) {
          auto const& t = std::get<ir::Text>(part).text;
          if(!t.empty()) blocks.push_back({{"type", "text"}, {"text", t}});
        }
      }
      if(blocks.empty()) continue;
      if(!messages.empty() && messages.back()["role"] == role)
        for(auto& b : blocks) messages.back()["content"].push_back(std::move(b));
      else messages.push_back({{"role", role}, {"content", std::move(blocks)}});
    }
  }
  static void freeze_projection(ProjectionState& state, WireStorage& storage) {
    state.messages.freeze(storage, true);
    state.system.freeze(storage);
  }
  static auto projection_splices(ProjectionState const& state) { return std::array{state.messages.splice("messages"), state.system.splice("system")}; }
  static ir::Json projection_payload(EndpointConfig const& config, ir::Request const& r, ProjectionState& state) {
    auto& messages = state.messages.tail;
    if(state.messages.empty()) messages.push_back({{"role", "user"}, {"content", "Continue."}});
    ir::Json body = {{"model", config.model_id}, {"messages", std::move(state.messages.tail)}, {"max_tokens", r.policy.max_output_tokens}};
    if(!state.system.empty()) body["system"] = std::move(state.system.tail);
    auto const& policy = r.policy;
    bool thinking = policy.thinking_level && *policy.thinking_level != ir::Thinking::off;
    if(policy.temperature && !thinking) body["temperature"] = *policy.temperature;
    if(policy.thinking_level == ir::Thinking::minimal) throw Unsupported("messages minimal thinking");
    if(policy.thinking_budget_tokens && (!thinking || *policy.thinking_budget_tokens < 1024 || *policy.thinking_budget_tokens >= policy.max_output_tokens))
      throw Unsupported("messages manual thinking budget");
    if(policy.thinking_level == ir::Thinking::off) body["thinking"] = {{"type", "disabled"}};
    else if(thinking) {
      body["output_config"] = {{"effort", thinking_wire(*policy.thinking_level)}};
      if(policy.thinking_budget_tokens) body["thinking"] = {{"type", "enabled"}, {"budget_tokens", *policy.thinking_budget_tokens}};
      else body["thinking"] = {{"type", "adaptive"}};
    }
    if(!r.tools.empty()) {
      body["tools"] = ir::Json::array();
      for(auto const& tool : r.tools) body["tools"].push_back({{"name", tool.name}, {"description", tool.description}, {"input_schema", tool.input_schema}});
      if(policy.tool_choice != "auto" && policy.tool_choice != "omit") {
        if(thinking && policy.tool_choice == "required") throw Unsupported("required tool choice with thinking");
        body["tool_choice"] = {{"type", policy.tool_choice == "required" ? "any" : policy.tool_choice}};
      }
    }
    return body;
  }
  static ir::Json payload(EndpointConfig const& config, ir::Request const& r) {
    ProjectionState state;
    append_projection(config, state, *r.messages);
    return projection_payload(config, r, state);
  }
  static http::Request prepare_http(EndpointConfig const& config, ir::Json& body, bool streaming) {
    auto url = trim_slash(config.base_url);
    if(!url.ends_with("/v1")) url += "/v1";
    url += "/messages";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    headers.push_back({"anthropic-version", "2023-06-01"});
    if(streaming) {
      body["stream"] = true;
      headers.push_back({"Accept", "text/event-stream"});
    }
    return {"POST", std::move(url), std::move(headers), std::nullopt, streaming ? http::Framing::auto_sse : http::Framing::bytes};
  }
  static http::Request encode(EndpointConfig const& config, ir::Request const& r, bool streaming) {
    auto body = payload(config, r);
    auto request = prepare_http(config, body, streaming);
    request.body = body.dump();
    return request;
  }
  static http::Request encode_count(EndpointConfig const& config, ir::Request const& request) {
    auto body = payload(config, request);
    body.erase("max_tokens");
    body.erase("temperature");
    auto url = trim_slash(config.base_url);
    if(!url.ends_with("/v1")) url += "/v1";
    url += "/messages/count_tokens";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    headers.push_back({"anthropic-version", "2023-06-01"});
    return {"POST", std::move(url), std::move(headers), body.dump()};
  }
  static CountResult decode_count(ir::Json value) noexcept { return decode_count_value(std::move(value), "input_tokens"); }
  using StreamDecoder = AnthropicDecoder;
  static Observation decode(EndpointConfig const& config, ir::Json value, std::string message_id) {
    return StreamDecoder::decode(config, std::move(value), std::move(message_id));
  }
};
}
extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ModuleV1 const* pal_model_module_v1() noexcept {
  using namespace pal::native_v1::model;
  using namespace pal::native_v1::model::shapes;
  static const ModuleV1 descriptor{module_abi, sizeof(ModuleV1), AnthropicConverter::shape, create_service<AnthropicConverter>, destroy_service};
  return &descriptor;
}
