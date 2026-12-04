#include "replay_repair.hpp"
#include "cache_affinity.hpp"
#include "tool_wire.hpp"
#include "anthropic_decoder.hpp"
namespace pal::native_v1::model::shapes {
struct AnthropicConverter {
  static constexpr char const* shape = "anthropic_messages";
  static constexpr SemanticFeatures features{true, true, true, true, false, true};
  static bool valid_effort(ir::Json const& value) {
    return value == "off" || value == "minimal" || value == "low" || value == "medium" || value == "high" || value == "xhigh" || value == "max";
  }
  static bool validate_model_option(std::string_view key, ir::Json const& value) {
    if(key == "cache_affinity") return cache_affinity_option(value);
    if(key == "turn_scoped_instructions" || key == "effort_updates") return value.is_boolean();
    if(key == "thinking_levels") return value.is_array() && std::all_of(value.begin(), value.end(), valid_effort);
    if(key == "native_origin") {
      if(!value.is_string()) return false;
      auto const& origin = value.get_ref<std::string const&>();
      return origin.size() == 64 && origin.find_first_not_of("0123456789abcdef") == origin.npos;
    }
    return generation_option(key, value, true);
  }

  // Native model strategy. Canonicalize only the name comparison, not the
  // actual upstream ID, and do not construct a temporary normalized string.
  static bool always_adaptive(std::string_view model) noexcept {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c; };
    constexpr std::string_view prefix = "anthropic/";
    if(model.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), model.begin(), [&](char a, char b) { return a == lower(b); }))
      model.remove_prefix(prefix.size());
    if(model.size() >= 9 && (model[model.size() - 9] == '-' || model[model.size() - 9] == '.') &&
       std::all_of(model.end() - 8, model.end(), [](char c) { return c >= '0' && c <= '9'; }))
      model.remove_suffix(9);
    constexpr std::string_view target = "claude-opus-5-5";
    return model.size() == target.size() &&
           std::equal(target.begin(), target.end(), model.begin(), [&](char a, char b) { return a == (b == '.' ? '-' : lower(b)); });
  }
  struct ProjectionState {
    WireArray messages, system;
  };
  static ShapeStatus append_projection(EndpointConfig const& config, ProjectionState& state, ir::MessageRange batch) {
    auto& messages = state.messages.tail;
    auto& system = state.system.tail;
    for(auto const& m : batch) {
      ir::Json blocks = ir::Json::array();
      if(m.instruction_scope == ir::Scope::next_user_message) {
        if(!model_boolean(config, "turn_scoped_instructions") || messages.empty() || (messages.back()["role"] != "user" && messages.back()["role"] != "system"))
          return unsupported_request("Messages scoped instruction requires a preceding user or tool result");
        for(auto const& part : m.parts) blocks.push_back({{"type", "text"}, {"text", std::get<ir::Text>(part).text}});
        messages.push_back({{"role", "system"}, {"clear_at", "next_user_message"}, {"content", std::move(blocks)}});
        continue;
      }
      auto text = message_text(m);
      if(state.messages.empty() && (m.role == ir::Role::system || (m.role == ir::Role::developer && m.prompt_region != ir::Region::active_dynamic))) {
        if(!text.empty()) system.push_back({{"type", "text"}, {"text", std::move(text)}});
        continue;
      }
      std::string role = m.role == ir::Role::assistant ? "assistant" : "user";
      if(m.replay) {
        auto const& payload = m.replay->payload;
        if(!payload.is_object() || payload.size() != 1 || !payload.contains("content") || !payload.at("content").is_array())
          return unsupported_request("messages replay envelope");
        blocks = payload.at("content");
        if(owns_cache_affinity(config))
          for(auto& block : blocks) strip_cache_control(block);
        SemanticDraftCore replay(m.message_id);
        for(std::size_t i = 0; i < blocks.size(); ++i) {
          auto decoded = read_anthropic_block(replay, blocks[i], i, false);
          if(auto* error = std::get_if<ir::Error>(&decoded)) return request_ir_failure(*error);
        }
        auto matched = replay.matches_result(m.parts);
        if(auto* error = std::get_if<ir::Error>(&matched)) return request_ir_failure(*error);
        if(!std::get<0>(matched)) return unsupported_request("messages replay semantics");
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
      if(auto marker = m.metadata.lookup("pal_effort_update")) {
        auto levels = config.model_options.find("thinking_levels");
        if(!model_boolean(config, "effort_updates") || !marker->is_object() || !marker->contains("effort") || !valid_effort(marker->at("effort")) ||
           !effort_binding(config, *marker) ||
           (levels != config.model_options.end() && std::find(levels->begin(), levels->end(), marker->at("effort")) == levels->end()))
          return unsupported_request("Messages effort update policy");
        if(auto origin = marker->find("route_origin"); origin != marker->end() && !origin->is_null() && *origin != "") {
          auto actual = config.model_options.find("native_origin");
          if(actual == config.model_options.end() || *actual != *origin) return unsupported_request("Messages effort update lineage");
        }
        if(!blocks.empty() && marker->at("effort") != "off")
          messages.push_back({{"role", "system"}, {"content", ir::Json::array()}, {"output_config", {{"effort", marker->at("effort")}}}});
      }
      if(blocks.empty()) continue;
      if(!messages.empty() && messages.back()["role"] == role)
        for(auto& b : blocks) messages.back()["content"].push_back(std::move(b));
      else messages.push_back({{"role", role}, {"content", std::move(blocks)}});
    }
    return {};
  }
  static ShapeStatus freeze_projection(ProjectionState& state, WireStorage& storage) {
    if(auto error = state.messages.freeze(storage, true)) return error;
    return state.system.freeze(storage);
  }
  static auto projection_splices(ProjectionState&& state) {
    return std::array{std::move(state.messages).take_splice("messages"), std::move(state.system).take_splice("system")};
  }
  static ShapeResult<ir::Json> projection_payload(EndpointConfig const& config, ir::Request const& r, ProjectionState& state) {
    auto& messages = state.messages.tail;
    if(state.messages.empty()) messages.push_back({{"role", "user"}, {"content", "Continue."}});
    ir::Json body = {{"model", config.model_id}, {"messages", std::move(state.messages.tail)}, {"max_tokens", r.policy.max_output_tokens}};
    if(!r.request_instructions.empty()) {
      if(!root_instructions_enabled(config)) return unsupported_request("messages request instructions policy");
      state.system.tail.push_back({{"type", "text"}, {"text", r.request_instructions}});
    }
    if(!state.system.empty()) body["system"] = std::move(state.system.tail);
    auto const& policy = r.policy;
    bool thinking = policy.thinking_level && *policy.thinking_level != ir::Thinking::off;
    bool const adaptive = always_adaptive(config.model_id);
    if(!adaptive && allows_temperature(config, policy, true)) body["temperature"] = *policy.temperature;
    if(policy.thinking_level == ir::Thinking::minimal) return unsupported_request("messages minimal thinking");
    if(policy.thinking_budget_tokens && (!thinking || *policy.thinking_budget_tokens < 1024 || *policy.thinking_budget_tokens >= policy.max_output_tokens))
      return unsupported_request("messages manual thinking budget");
    if(adaptive && (policy.thinking_level == ir::Thinking::off || policy.thinking_budget_tokens))
      return unsupported_request("always adaptive messages thinking");
    if(policy.thinking_level == ir::Thinking::off) body["thinking"] = {{"type", "disabled"}};
    else if(thinking) {
      auto effort = thinking_wire(*policy.thinking_level);
      if(auto* error = std::get_if<Failure>(&effort)) return std::move(*error);
      body["output_config"] = {{"effort", std::get<0>(effort)}};
      if(!adaptive) {
        if(policy.thinking_budget_tokens) body["thinking"] = {{"type", "enabled"}, {"budget_tokens", *policy.thinking_budget_tokens}};
        else body["thinking"] = {{"type", "adaptive"}};
      }
    }
    if(!ir::tool_definitions(r.tools).empty()) {
      body["tools"] = ir::Json::array();
      for(auto const& tool : ir::tool_definitions(r.tools))
        body["tools"].push_back({{"name", tool.name}, {"description", tool.description}, {"input_schema", tool.input_schema}});
      if(policy.tool_choice != "auto" && policy.tool_choice != "omit") {
        auto const choice = policy.tool_choice == "required" ? "any" : policy.tool_choice;
        if(!thinking || choice != "any") body["tool_choice"] = {{"type", choice}};
      }
    }
    return body;
  }
  static ShapeResult<ir::Json> payload(EndpointConfig const& config, ir::Request const& r) { return compose_projection<AnthropicConverter>(config, r); }
  static ShapeStatus finalize_generation(EndpointConfig const& config, ir::Request const& request, ir::Json& payload) {
    return apply_cache_affinity(config, request, payload);
  }
  static http::Request prepare_http(EndpointConfig const& config, ir::Json& body, bool streaming) {
    auto url = trim_slash(config.base_url);
    if(!url.ends_with("/v1")) url += "/v1";
    url += "/messages";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    headers.push_back({"anthropic-version", "2023-06-01"});
    auto add_beta = [&](std::string_view beta) {
      auto same_name = [](std::string_view name) {
        constexpr std::string_view key = "anthropic-beta";
        return name.size() == key.size() && std::equal(key.begin(), key.end(), name.begin(),
                                                       [](char a, char b) { return a == (b >= 'A' && b <= 'Z' ? static_cast<char>(b + 'a' - 'A') : b); });
      };
      auto found = std::find_if(headers.begin(), headers.end(), [&](auto const& header) { return same_name(header.name); });
      if(found == headers.end()) {
        headers.push_back({"anthropic-beta", std::string(beta)});
        return;
      }
      std::string_view values = found->value;
      while(!values.empty()) {
        auto split = values.find(',');
        auto item = values.substr(0, split);
        auto nonblank = item.find_first_not_of(" \t");
        if(nonblank != item.npos && item.substr(nonblank, item.find_last_not_of(" \t") - nonblank + 1) == beta) return;
        if(split == values.npos) break;
        values.remove_prefix(split + 1);
      }
      if(!found->value.empty()) found->value += ',';
      found->value += beta;
    };
    if(model_boolean(config, "turn_scoped_instructions")) add_beta("mid-conversation-system-clear-at-2026-08-21");
    if(model_boolean(config, "effort_updates")) add_beta("mid-conversation-output-config-2026-07-01");
    if(streaming) {
      body["stream"] = true;
      headers.push_back({"Accept", "text/event-stream"});
    }
    return {"POST", std::move(url), std::move(headers), std::nullopt, streaming ? http::Framing::auto_sse : http::Framing::bytes};
  }
  static ShapeResult<http::Request> encode(EndpointConfig const& config, ir::Request const& r, bool streaming) {
    auto body_result = payload(config, r);
    if(auto* error = std::get_if<Failure>(&body_result)) return std::move(*error);
    auto body = std::move(std::get<0>(body_result));
    if(auto error = finalize_generation(config, r, body)) return std::move(*error);
    auto request = prepare_http(config, body, streaming);
    auto encoded = dump_wire(body);
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    request.body = std::move(std::get<0>(encoded));
    return request;
  }
  static ShapeResult<http::Request> prepare_count_http(EndpointConfig const& config, ir::Json& body, CountMode mode) {
    if(mode != CountMode::generation) return unsupported_request("messages compact-source count");
    body.erase("max_tokens");
    body.erase("temperature");
    auto url = trim_slash(config.base_url);
    if(!url.ends_with("/v1")) url += "/v1";
    url += "/messages/count_tokens";
    auto headers = config.headers;
    headers.push_back({"Content-Type", "application/json"});
    headers.push_back({"anthropic-version", "2023-06-01"});
    auto add_beta = [&](std::string_view beta) {
      auto same_name = [](std::string_view name) {
        constexpr std::string_view key = "anthropic-beta";
        return name.size() == key.size() && std::equal(key.begin(), key.end(), name.begin(),
                                                       [](char a, char b) { return a == (b >= 'A' && b <= 'Z' ? static_cast<char>(b + 'a' - 'A') : b); });
      };
      auto found = std::find_if(headers.begin(), headers.end(), [&](auto const& header) { return same_name(header.name); });
      if(found == headers.end()) {
        headers.push_back({"anthropic-beta", std::string(beta)});
        return;
      }
      std::string_view values = found->value;
      while(!values.empty()) {
        auto split = values.find(',');
        auto item = values.substr(0, split);
        auto nonblank = item.find_first_not_of(" \t");
        if(nonblank != item.npos && item.substr(nonblank, item.find_last_not_of(" \t") - nonblank + 1) == beta) return;
        if(split == values.npos) break;
        values.remove_prefix(split + 1);
      }
      if(!found->value.empty()) found->value += ',';
      found->value += beta;
    };
    if(model_boolean(config, "turn_scoped_instructions")) add_beta("mid-conversation-system-clear-at-2026-08-21");
    if(model_boolean(config, "effort_updates")) add_beta("mid-conversation-output-config-2026-07-01");
    return http::Request{"POST", std::move(url), std::move(headers), std::nullopt};
  }
  static ShapeResult<http::Request> encode_count(EndpointConfig const& config, ir::Request const& request, CountMode mode) {
    auto value = payload(config, request);
    if(auto* error = std::get_if<Failure>(&value)) return std::move(*error);
    auto body = std::move(std::get<0>(value));
    auto lower = prepare_count_http(config, body, mode);
    if(auto* error = std::get_if<Failure>(&lower)) return std::move(*error);
    auto encoded = dump_wire(body);
    if(auto* error = std::get_if<Failure>(&encoded)) return std::move(*error);
    auto result = std::move(std::get<0>(lower));
    result.body = std::move(std::get<0>(encoded));
    return result;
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

extern "C" __attribute__((visibility("default"))) pal::native_v1::model::ReplayRepairV1 const* pal_model_replay_repair_v1() noexcept {
  using namespace pal::native_v1::model;
  using namespace pal::native_v1::model::shapes;
  static const ReplayRepairV1 descriptor{replay_repair_abi, sizeof(ReplayRepairV1), AnthropicConverter::shape,
                                         [](pal::native_v1::ir::Replay source, std::vector<std::string> ids) noexcept -> ReplayRepairResult {
                                           if(source.shape.value != AnthropicConverter::shape) return {};
                                           return repair::sequence(std::move(source), ids, "content", "tool_use", "id");
                                         }};
  return &descriptor;
}
