#pragma once
#include "dialogue.hpp"
#include "tool_facet.hpp"

namespace pal::native_v1::bootstrap {
using ObservationPayload = std::variant<ir::Json, Fault>;
inline NativeToolHandler observation_handler(std::string module, std::string alias, std::function<ObservationPayload(std::string)> observe) {
  return [module = std::move(module), alias = std::move(alias), observe = std::move(observe)](ToolCallRequest request) -> ToolCallOutcome {
    ToolCallResult result;
    result.provider_id = "builtin:" + module;
    auto& value = result.result.value;
    value.call_id = std::move(request.call_id);
    value.name = std::move(request.tool_name);
    if(!request.arguments.is_object() || !request.arguments.empty()) {
      value.ok = false;
      value.status = "error";
      value.effect = ir::Effect::not_started;
      value.content =
          ir::Json{{"ok", false}, {"error", {{"code", "invalid_arguments"}, {"message", alias + " takes no arguments"}, {"retry", "correct_input"}}}}.dump();
      result.receipt = InvocationReceipt{InvocationKind::rejected, ir::Effect::not_started, execution::Retry::correct_input};
    } else {
      auto timestamp = dialogue_timestamp();
      if(!timestamp) return Fault{FaultKind::unavailable, Extent::not_applied, "observation timestamp unavailable"};
      auto payload = observe(std::move(*timestamp));
      if(auto* error = std::get_if<Fault>(&payload)) return std::move(*error);
      auto document = std::get<ir::Json>(std::move(payload));
      if(ir::validate_wire_json(document)) return Fault{FaultKind::unavailable, Extent::not_applied, "invalid observation payload"};
      value.content = document.dump();
      value.ok = true;
      value.status = "ok";
      value.effect = ir::Effect::none;
      result.receipt = InvocationReceipt{InvocationKind::complete, ir::Effect::none};
    }
    result.result.structured_json = value.content;
    return result;
  };
}
}
