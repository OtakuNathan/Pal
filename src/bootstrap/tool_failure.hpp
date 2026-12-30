#pragma once
#include "../include/pal_native/transfer.hpp"
#include "tool_facet.hpp"
#include <nlohmann/json.hpp>

namespace pal::native_v1::bootstrap {
// A facade can report a failed step, never choose the effect of that failure.
// Keep provider-returned outcomes (with their own explicit receipts) separate.
inline std::optional<ToolFacetInvokeReply>
invocation_failure(std::string code, std::string provider, std::string detail) noexcept {
    using execution::Retry;
    using ir::Effect;
    using enum InvocationKind;
    ToolFacetInvokeReply out;
    out.transport_ok = true;
    out.provider_id.assign(transfer::move(provider));
    out.status.assign("error");
    std::string retry;
    std::optional<std::string> message;
    if (code == "unknown_tool" || code == "invalid_arguments") {
        out.receipt.emplace(InvocationReceipt{rejected, Effect::not_started, Retry::correct_input});
        retry.assign("correct_input");
        message.emplace(code == "unknown_tool" ? "unknown tool: " + detail
                                               : transfer::move(detail));
    } else if (code == "handler_error" || code == "invalid_tool_outcome") {
        if (code == "invalid_tool_outcome" && !detail.empty())
            return {};
        out.receipt.emplace(InvocationReceipt{failed, Effect::unknown, Retry::reconcile_first});
        retry.assign("reconcile_first");
        message.emplace(code == "handler_error" ? transfer::move(detail)
                                                : "Provider returned an invalid tool result.");
    } else {
        if (code == "policy_denied") {
            code.assign("approval_denied");
            message.emplace("tool '" + detail +
                            "' requires explicit authorization and was rejected");
        } else if (!detail.empty() ||
                   (code != "approval_denied" && code != "approval_cancelled" &&
                    code != "approval_expired" && code != "approval_unavailable")) {
            return {};
        }
        out.status.assign("rejected");
        out.receipt.emplace(InvocationReceipt{rejected, Effect::not_started, Retry::do_not_retry});
        retry.assign("do_not_retry");
    }
    const char* advice =
        code == "unknown_tool"        ? "Use search_tools to find a currently available alias."
        : code == "invalid_arguments" ? "Correct the indicated fields using the tool contract."
        : retry == "reconcile_first"
            ? "Verify the affected state before retrying. If it cannot be verified, stop and ask the user."
            : "Stop and report the approval decision. Do not repeat the operation without authorization.";
    out.model_metadata_json.assign(nlohmann::json{{"code", code}, {"recovery", advice}}.dump());
    // Preserve the machine receipt separately. A public cause belongs to the
    // control channel even when the body budget is exhausted.
    if (message)
        out.meta.assign(*message);
    std::string body = R"({"ok": false, "error": {"code": ")" + code + "\"";
    if (message)
        body += ", \"message\": " + nlohmann::json(*transfer::move(message)).dump(-1, ' ', true);
    body += ", \"retry\": \"" + retry + "\"}}";
    if (body.size() > 16 * 1024 * 1024)
        return {};
    out.structured_json.assign(transfer::move(body));
    return out;
}
}
