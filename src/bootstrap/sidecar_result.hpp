#pragma once
#include "sidecar_catalogue.hpp"
#include "tool_failure.hpp"

namespace pal::native_v1::bootstrap::sidecar_host {
inline ToolFacetInvokeReply failure(std::string id, std::string code, std::string message,
                                    bool submitted) {
    ToolFacetInvokeReply out;
    out.transport_ok = true;
    out.status = submitted ? "error" : "rejected";
    out.provider_id = std::move(id);
    out.receipt =
        InvocationReceipt{submitted ? InvocationKind::failed : InvocationKind::rejected,
                          submitted ? ir::Effect::unknown : ir::Effect::not_started,
                          submitted ? execution::Retry::reconcile_first : execution::Retry::safe};
    out.content = std::move(message);
    out.structured_json =
        Json{{"ok", false}, {"error", {{"code", code}, {"message", out.content}}}}.dump();
    out.model_metadata_json =
        Json{{"code", std::move(code)},
             {"recovery", submitted ? "Verify the affected state before retrying."
                                    : "Inspect plugin status and retry once it is available."}}
            .dump();
    return out;
}
inline std::optional<ir::Effect> effect_of(Json const& value) {
    using enum ir::Effect;
    if (value == "none")
        return none;
    if (value == "not_started")
        return not_started;
    if (value == "not_applied")
        return not_applied;
    if (value == "applied")
        return applied;
    if (value == "unknown")
        return unknown;
    return {};
}
inline std::optional<execution::Retry> retry_of(Json const& value) {
    using enum execution::Retry;
    if (value == "correct_input")
        return correct_input;
    if (value == "safe")
        return safe;
    if (value == "reconcile_first")
        return reconcile_first;
    if (value == "do_not_retry")
        return do_not_retry;
    return {};
}
// A reservation is specific to one attachment. Only a newly admitted token
// can be retracted when its accompanying business payload is malformed.
struct RejectedDelivery {
    std::string token;
};
using Decoded = std::variant<ToolFacetInvokeReply, RejectedDelivery>;
inline Decoded decode(std::string id, Endpoint endpoint, transport::Response result) noexcept {
    if (auto* error = std::get_if<transport::Trouble>(&result)) {
        bool sent = error->submitted;
        return failure(
            id, sent ? "plugin_submission_unknown" : "plugin_not_submitted",
            sent
                ? "Plugin connection failed after submission. Verify the effect before retrying."
                : "Plugin request was not submitted. Inspect the provider and retry when available.",
            sent);
    }
    auto reply = std::get<sidecar::Receipt>(std::move(result));

    if (!reply.accepted) {
        if (reply.body == "busy")
            return failure(id, "plugin_busy",
                           "Plugin capacity exhausted. Wait for pending calls to complete.", false);
        if (reply.body == "schema_unavailable")
            return failure(
                id, "plugin_schema_unavailable",
                "The handler did not run. Repair the provider's input schema and reload the plugin before retrying.",
                false);
        if (reply.body == "unknown_tool")
            return failure(
                id, "unknown_tool",
                "Plugin does not recognize this tool. Inspect the installed contract before retrying.",
                false);
        if (reply.body == "policy_denied" || reply.body == "approval_denied")
            return *invocation_failure("approval_denied", id, {});
        if (reply.body == "handler_failed_check_effect")
            return failure(id, "handler_error",
                           "The plugin handler failed before it confirmed the result.", true);
        if (reply.body == "cancelled_check_effect")
            return failure(id, "plugin_cancelled", "The plugin call was cancelled after dispatch.",
                           true);
        if (reply.body == "stale_consent")
            return failure(id, "stale_consent",
                           "The approval no longer matches the pending operation.", true);
        auto reason = Json::parse(reply.body, nullptr, false);
        if (reason.is_object() && reason.size() == 2 && reason.contains("field") &&
            reason["field"].is_string() && reason.contains("rule") && reason["rule"].is_string())
            return *invocation_failure("invalid_arguments", id,
                                       "Field " + reason["field"].get<std::string>() +
                                           " violates " + reason["rule"].get<std::string>() +
                                           ". Check man_tool for the accepted input.");
        return failure(id, "plugin_unconfirmed",
                       "The handler did not confirm completion. Verify its effect before retrying.",
                       true);
    }
    auto value = Json::parse(reply.body, nullptr, false);
    std::string reservation;
    auto malformed = [&]() -> Decoded {
        if (!reservation.empty())
            return RejectedDelivery{std::move(reservation)};
        return failure(id, "invalid_plugin_reply",
                       "Invalid plugin receipt. Verify the effect before retrying.", true);
    };
    if (auto token = value.find("delivery_token"); token != value.end()) {
        if (!token->is_string())
            return malformed();
        auto text = token->get<std::string>();
        if (text.empty() || text.size() > 128 ||
            text.find_first_not_of(
                "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") != text.npos ||
            !endpoint->reserve(text))
            return malformed();
        reservation = std::move(text);
    }
    if (value.is_object() && value.size() == 1 && value.contains("transform")) {
        auto& transform = value["transform"];
        if (!transform.is_array() || transform.size() != 2 ||
            !std::ranges::all_of(transform, [](auto const& part) {
                return part.is_string() && !part.template get_ref<std::string const&>().empty();
            }))
            return malformed();
        ToolFacetInvokeReply out;
        out.transport_ok = true;
        out.provider_id = id;
        out.transform =
            ToolTransform{transform[0].get<std::string>(), transform[1].get<std::string>()};
        return out;
    }
    if (!value.is_object() || !value.contains("ok") || !value["ok"].is_boolean() ||
        !value.contains("content") || !value["content"].is_string() || !value.contains("effect") ||
        !value.contains("retry"))
        return malformed();
    ToolFacetInvokeReply out;
    out.provider_id = id;
    out.ok = value["ok"].get<bool>();
    out.status = out.ok ? "ok" : "error";
    auto effect = effect_of(value["effect"]);
    auto retry = retry_of(value["retry"]);
    if (!effect ||
        (out.ok && (!value["retry"].is_null() || *effect == ir::Effect::not_started ||
                    *effect == ir::Effect::unknown)) ||
        (!out.ok &&
         (!retry || value["content"].get_ref<std::string const&>().empty() ||
          (*effect == ir::Effect::unknown &&
           (*retry == execution::Retry::safe || *retry == execution::Retry::correct_input)))))
        return malformed();
    out.receipt =
        InvocationReceipt{out.ok ? InvocationKind::complete
                                 : (*effect == ir::Effect::not_started ? InvocationKind::rejected
                                                                       : InvocationKind::failed),
                          *effect, retry};
    out.content = std::move(value["content"].get_ref<std::string&>());
    for (auto const key : {"structured", "metadata"}) {
        auto item = value.find(key);
        if (item == value.end() || item->is_null())
            continue;
        if (!item->is_object())
            return malformed();
        (std::string_view(key) == "structured" ? out.structured_json : out.model_metadata_json) =
            item->dump();
    }
    if (auto details = value.find("detail"); details != value.end() && !details->is_null()) {
        auto const& d = *details;
        if (!d.is_object() || !d.contains("status") || !d["status"].is_string() ||
            !d.contains("kind") || !d["kind"].is_string() || !d.contains("stop") ||
            !d["stop"].is_boolean() || !d.contains("finalize") || !d["finalize"].is_boolean())
            return malformed();
        out.status = d["status"].get<std::string>();
        if (out.status.empty() || out.status.size() > 80)
            return malformed();
        if (d["kind"] == "rejected" && !out.ok && *effect == ir::Effect::not_started)
            out.receipt->kind = InvocationKind::rejected;
        else if (d["kind"] == "failed" && !out.ok)
            out.receipt->kind = InvocationKind::failed;
        else if (d["kind"] != "complete" || !out.ok)
            return malformed();
        out.finalization_required = d["finalize"].get<bool>();
        out.stop_after_batch = d["stop"].get<bool>();
        for (auto key : {"stagnation_text", "stagnation_structured"}) {
            if (!d.contains(key) || d[key].is_null())
                continue;
            if (!d[key].is_string())
                return malformed();
            (std::string_view(key) == "stagnation_text" ? out.stagnation_text
                                                        : out.stagnation_structured_json) =
                d[key].get<std::string>();
        }
        if (d.contains("contexts")) {
            if (!d["contexts"].is_array() || d["contexts"].size() > 64)
                return malformed();
            for (auto const& ctx : d["contexts"]) {
                if (!ctx.is_array() || ctx.size() != 4 || !ctx[0].is_string() ||
                    !ctx[1].is_string() || !ctx[2].is_string() || !ctx[3].is_array() ||
                    !Json::parse(ctx[2].get_ref<std::string const&>(), nullptr, false)
                         .is_object() ||
                    !std::ranges::all_of(ctx[3], [](auto const& part) { return part.is_string(); }))
                    return malformed();
                out.contexts.push_back({ctx[0].get<std::string>(), ctx[1].get<std::string>(),
                                        ctx[2].get<std::string>(),
                                        ctx[3].get<std::vector<std::string>>()});
            }
        }
        if (d.contains("refresh")) {
            if (d["refresh"] != true || value.contains("delivery_token"))
                return malformed();
            out.refresh_provider = id;
        }
        if (d.contains("captures")) {
            if (!value.contains("delivery_token") || !d["captures"].is_array() ||
                d["captures"].empty() || d["captures"].size() > 64)
                return malformed();
            for (auto const& capture : d["captures"]) {
                auto hex = [](Json const& field, size_t limit) {
                    if (!field.is_string())
                        return false;
                    auto const& v = field.get_ref<std::string const&>();
                    return v.size() == limit && v.find_first_not_of("0123456789abcdef") == v.npos;
                };
                if (!capture.is_array() || capture.size() != 4 || !hex(capture[0], 32) ||
                    !hex(capture[1], 64) || !capture[2].is_number_unsigned() ||
                    !capture[3].is_string() ||
                    capture[3].get_ref<std::string const&>().size() > 4096)
                    return malformed();
                out.captures.push_back({capture[0].get<std::string>(),
                                        capture[1].get<std::string>(), capture[2].get<Id>(),
                                        capture[3].get<std::string>()});
            }
        }
    }
    if (!reservation.empty())
        out.delivery_token = id + ":" + std::to_string(reply.attachment) + ":" + reservation;
    out.transport_ok = true;
    return out;
}
}
