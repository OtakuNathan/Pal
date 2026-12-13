#pragma once
#include "dialogue.hpp"
#include "tool_facet.hpp"

namespace pal::native_v1::bootstrap {
struct ObservationRejected {
    std::string code, message;
};
struct ObservationFailure {
    std::string code, message;
    int system{};
};
using ObservationPayload = std::variant<ir::Json, Fault, ObservationRejected, ObservationFailure>;
inline NativeToolHandler
inspection_handler(std::string module,
                   std::function<ObservationPayload(ir::Json, std::string)> observe) {
    return [module = std::move(module),
            observe = std::move(observe)](ToolCallRequest request) -> ToolCallOutcome {
        ToolCallResult result;
        result.provider_id = "builtin:" + module;
        auto& value = result.result.value;
        value.call_id = std::move(request.call_id);
        value.name = std::move(request.tool_name);
        auto timestamp = dialogue_timestamp();
        if (!timestamp)
            return Fault{FaultKind::unavailable, Extent::not_applied,
                         "observation timestamp unavailable"};
        auto payload = observe(std::move(request.arguments), std::move(*timestamp));
        if (auto* error = std::get_if<Fault>(&payload))
            return std::move(*error);
        if (auto* failed = std::get_if<ObservationFailure>(&payload)) {
            value.ok = false;
            value.status = "error";
            value.effect = ir::Effect::none;
            value.content = ir::Json{{"ok", false},
                                     {"error",
                                      {{"code", failed->code},
                                       {"message", failed->message},
                                       {"system", failed->system},
                                       {"retry", "safe"}}}}
                                .dump();
            result.receipt =
                InvocationReceipt{InvocationKind::failed, ir::Effect::none, execution::Retry::safe};
        } else if (auto* rejection = std::get_if<ObservationRejected>(&payload)) {
            value.ok = false;
            value.status = "error";
            value.effect = ir::Effect::not_started;
            value.content = ir::Json{{"ok", false},
                                     {"error",
                                      {{"code", rejection->code},
                                       {"message", rejection->message},
                                       {"retry", "correct_input"}}}}
                                .dump();
            result.receipt = InvocationReceipt{InvocationKind::rejected, ir::Effect::not_started,
                                               execution::Retry::correct_input};
        } else {
            auto document = std::get<ir::Json>(std::move(payload));
            if (ir::validate_wire_json(document))
                return Fault{FaultKind::unavailable, Extent::not_applied,
                             "invalid observation payload"};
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

inline NativeToolHandler
observation_handler(std::string module, std::string alias,
                    std::function<ObservationPayload(std::string)> observe) {
    return inspection_handler(std::move(module),
                              [alias = std::move(alias), observe = std::move(observe)](
                                  ir::Json arguments, std::string timestamp) -> ObservationPayload {
                                  if (!arguments.is_object() || !arguments.empty())
                                      return ObservationRejected{"invalid_arguments",
                                                                 alias + " takes no arguments"};
                                  return observe(std::move(timestamp));
                              });
}
}
