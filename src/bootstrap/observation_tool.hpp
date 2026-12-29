#pragma once
#include "../include/pal_native/transfer.hpp"
#include "dialogue.hpp"
#include "pal_native/bind_once.hpp"
#include "tool_facet.hpp"

namespace pal::native_v1::bootstrap {
struct ObservationRejected {
    std::string code, message;
};
struct ObservationFailure {
    std::string code, message;
    int system{};
};
// Bounded inspection output may contain usable rows as well as read errors.
// Keep the document and the failed receipt together through serialization.
struct ObservationPartial {
    ir::Json document;
};
using ObservationPayload =
    std::variant<ir::Json, Fault, ObservationRejected, ObservationFailure, ObservationPartial>;
inline ToolCallOutcome inspection_receipt(std::string_view module, std::string id, std::string name,
                                          ObservationPayload payload) {
    if (std::holds_alternative<Fault>(payload))
        return std::get<Fault>(transfer::move(payload));
    ToolCallResult result;
    result.provider_id.assign("builtin:").append(module);
    auto* value = &result.result.value;
    value->call_id.assign(transfer::move(id));
    value->name.assign(transfer::move(name));
    if (auto* failed = std::get_if<ObservationFailure>(&payload)) {
        value->ok = false;
        value->status.assign("error");
        value->effect.emplace(ir::Effect::none);
        value->content.assign(ir::Json{
            {"ok", false},
            {"error",
             {{"code", failed->code},
              {"message", failed->message},
              {"system", failed->system},
              {"retry", "safe"}}}}.dump());
        result.receipt.emplace(
            InvocationReceipt{InvocationKind::failed, ir::Effect::none, execution::Retry::safe});
    } else if (auto* rejection = std::get_if<ObservationRejected>(&payload)) {
        value->ok = false;
        value->status.assign("error");
        value->effect.emplace(ir::Effect::not_started);
        value->content.assign(ir::Json{{"ok", false},
                                       {"error",
                                        {{"code", rejection->code},
                                         {"message", rejection->message},
                                         {"retry", "correct_input"}}}}
                                  .dump());
        result.receipt.emplace(InvocationReceipt{InvocationKind::rejected, ir::Effect::not_started,
                                                 execution::Retry::correct_input});
    } else {
        bool partial = std::holds_alternative<ObservationPartial>(payload);
        auto document = partial ? std::get<ObservationPartial>(transfer::move(payload)).document
                                : std::get<ir::Json>(transfer::move(payload));
        if (ir::validate_wire_json(&document))
            return Fault{FaultKind::unavailable, Extent::not_applied,
                         "invalid observation payload"};
        value->content.assign(document.dump());
        value->effect.emplace(ir::Effect::none);
        if (partial) {
            value->ok = false;
            value->status.assign("error");
            result.receipt.emplace(InvocationReceipt{InvocationKind::failed, ir::Effect::none,
                                                     execution::Retry::safe});
        } else
            result.receipt.emplace(InvocationReceipt{InvocationKind::complete, ir::Effect::none});
    }
    result.result.structured_json.emplace(value->content);
    return result;
}
// The worker may own a scoped capture writer. Keep it local to the invocation,
// and erase the callable only at the actual NativeToolHandler boundary.
template <class Inspect> struct Inspection {
    std::string module;
    Inspect inspect;
    ToolCallOutcome operator()(ToolCallRequest request) {
        auto timestamp = dialogue_timestamp();
        if (!timestamp)
            return Fault{FaultKind::unavailable, Extent::not_applied,
                         "observation timestamp unavailable"};
        auto payload =
            inspect(std::exchange(request.arguments, {}), transfer::move(timestamp).value());
        auto id = std::exchange(request.call_id, {});
        return inspection_receipt(module, transfer::move(id), transfer::move(request).tool_name,
                                  transfer::move(payload));
    }
};
template <class Inspect> auto inspection_handler(std::string module, Inspect inspect) {
    return Inspection<Inspect>{transfer::move(module), transfer::move(inspect)};
}
template <class Observe> struct NoArgumentObservation {
    std::string alias;
    Observe observe;
    ObservationPayload operator()(ir::Json arguments, std::string timestamp) {
        if (!arguments.is_object() || !arguments.empty())
            return ObservationRejected{"invalid_arguments", alias + " takes no arguments"};
        return observe(transfer::move(timestamp));
    }
};
template <class Observe>
auto observation_handler(std::string module, std::string alias, Observe observe) {
    return inspection_handler(
        transfer::move(module),
        NoArgumentObservation<Observe>{transfer::move(alias), transfer::move(observe)});
}
template <class Handler> auto prepared_inspection(Handler handler, ToolCallRequest request) {
    return ff_static::bind_once(
        [](Handler run, ToolCallRequest input) { return run(transfer::move(input)); },
        transfer::move(handler), transfer::move(request));
}
}
