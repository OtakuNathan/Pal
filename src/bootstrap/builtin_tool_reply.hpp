#pragma once
#include "tool_execution_port.hpp"

namespace pal::native_v1::bootstrap {
// A built-in tool supplies one receipt. Its visible status and the execution
// sideband must describe that same outcome, even if the text is clipped.
struct BuiltinToolReply {
    std::string provider, call, alias;
    using Advice = ToolCallResult::FailureAdvice;
    [[nodiscard]] ToolCallResult text(InvocationReceipt receipt, std::string content) const {
        ToolCallResult out;
        out.provider_id.assign(provider);
        auto* value = &out.result.value;
        value->call_id.assign(call);
        value->name.assign(alias);
        value->content.assign(transfer::move(content));
        value->ok = receipt.kind == InvocationKind::complete;
        value->status.assign(value->ok ? "ok" : "error");
        value->effect.emplace(receipt.effect);
        out.receipt.emplace(receipt);
        return out;
    }
    [[nodiscard]] ToolCallResult structured(InvocationReceipt receipt, std::string document,
                                            std::optional<std::string> display,
                                            std::optional<Advice> advice) const {
        auto out = text(receipt, display ? transfer::move(display).value() : document);
        out.result.structured_json.emplace(transfer::move(document));
        if (advice)
            out.failure_advice.emplace(transfer::move(advice).value());
        return out;
    }
    [[nodiscard]] ToolCallResult structured(InvocationReceipt receipt, std::string document) const {
        return structured(transfer::move(receipt), transfer::move(document), {}, {});
    }

    [[nodiscard]] ToolCallResult structured(InvocationReceipt receipt, std::string document,
                                            std::optional<std::string> display) const {
        return structured(transfer::move(receipt), transfer::move(document),
                          transfer::move(display), {});
    }
};
}
