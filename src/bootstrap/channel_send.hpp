#pragma once
#include "builtin_tool_reply.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "tool_facet.hpp"
#include "../channel/active_message.hpp"
#include <pal_native/text_trim.hpp>
#include <openssl/rand.h>
#include <array>

namespace pal::native_v1::bootstrap::channel_send {
using Send = std::function<channel::MessageAdmission(channel::ActiveMessage)>;
using ir::Json;
inline std::string message_id() {
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), bytes.size()) != 1)
        return {};
    bytes[6] = (bytes[6] & 15) | 64;
    bytes[8] = (bytes[8] & 63) | 128;
    constexpr char hex[] = "0123456789abcdef";
    std::string id;
    id.reserve(36);
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            id += '-';
        id += hex[bytes[i] >> 4];
        id += hex[bytes[i] & 15];
    }
    return id;
}
struct MessageReply {
    BuiltinToolReply output;
    std::string name;
    [[nodiscard]] ToolCallOutcome finish(Json payload, InvocationReceipt receipt,
                                         std::optional<BuiltinToolReply::Advice> advice) const {
        if (!name.empty())
            wire_json::put(&payload, "channel_id", name);
        return output.structured(receipt, payload.dump(), {}, transfer::move(advice));
    }
    ToolCallOutcome reject(std::string code, std::string_view detail) const {
        auto advice = ToolCallResult::FailureAdvice{
            code,
            code == "peer_reply_must_use_final"
                ? "Reply to the current conversation using the normal final response."
            : code == "channel_disabled"
                ? "Use inspect_channel_endpoint to check the endpoint. Ask the user before enabling it."
            : code == "channel_not_found" || code == "active_send_unsupported"
                ? "Check list_channel_endpoints for an enabled endpoint that supports sending."
                : "Correct the endpoint name and message according to the reported constraint."};
        return finish(
            {{"error_code", code},
             {"reason", detail.empty() ? std::string_view(code) : detail},
             {"kind", "rejected"},
             {"retry", "correct_input"}},
            {InvocationKind::rejected, ir::Effect::not_started, execution::Retry::correct_input},
            transfer::move(advice));
    }
    ToolCallOutcome reject(std::string code) const {
        return reject(transfer::move(code), {});
    }

    ToolCallOutcome failed(std::string code) const {
        return finish({{"error_code", code}, {"kind", "failed"}, {"retry", "safe"}},
                      {InvocationKind::failed, ir::Effect::not_started, execution::Retry::safe},
                      {});
    }
};
inline NativeToolSpec declaration(Send send) {
    std::string alias = "send_channel_message";
    auto description = "Send an ordinary text message through a configured channel endpoint.";
    ir::Json schema{
        {"type", "object"},
        {"additionalProperties", false},
        {"required", Json::array({"name", "message"})},
        {"properties",
         {{"name",
           {{"type", "string"},
            {"minLength", 1},
            {"description", "Configured endpoint name returned by list_channel_endpoints."}}},
          {"message",
           {{"type", "string"},
            {"minLength", 1},
            {"description", "Ordinary text message to send through that endpoint."}}}}}};
    auto invoke = [send = transfer::move(send)](ToolCallRequest req) -> ToolCallOutcome {
        MessageReply reply{
            {"builtin:channel", std::exchange(req.call_id, {}), "send_channel_message"}, {}};
        auto* args = &req.arguments;
        if (!args->contains("name"))
            return reply.reject("invalid_arguments", "name is required");
        if (!(*args)["name"].is_string())
            return reply.reject("invalid_arguments", "name must be a string");
        if (!args->contains("message"))
            return reply.reject("invalid_arguments", "message is required");
        if (!(*args)["message"].is_string())
            return reply.reject("invalid_arguments", "message must be a string");
        if (args->size() != 2)
            return reply.reject("invalid_arguments",
                                "unexpected argument; accepted fields: name, message");
        auto endpoint = text::strip((*args)["name"].get<std::string>());
        if (endpoint.empty())
            return reply.reject("channel_name_required", "name must not be blank");
        if (endpoint.find('\0') != endpoint.npos)
            return reply.reject("invalid_arguments", "name must not contain NUL");
        auto body = (*args)["message"].get<std::string>();
        if (body.find('\0') != body.npos)
            return reply.reject("invalid_arguments", "message must not contain NUL");
        auto trimmed = text::strip(body);
        if (trimmed.empty())
            return reply.reject("message_required", "message must not be blank");
        if (trimmed.starts_with('/'))
            return reply.reject("slash_command_not_allowed",
                                "message must be ordinary text, not a slash command");
        reply.name.assign(transfer::move(endpoint));
        auto id = message_id();
        if (id.empty())
            return reply.failed("message_id_unavailable");
        using A = channel::MessageAdmission;
        switch (send({transfer::move(req).turn_id, reply.name, id, transfer::move(body)})) {
        case A::accepted:
            return reply.finish({{"message_id", id}, {"status", "accepted"}},
                                {InvocationKind::complete, ir::Effect::applied}, {});
        case A::missing:
            return reply.reject("channel_not_found");
        case A::disabled:
            return reply.reject("channel_disabled");
        case A::unsupported:
            return reply.reject("active_send_unsupported");
        case A::peer_reply:
            return reply.reject("peer_reply_must_use_final");
        case A::busy:
            return reply.failed("channel_busy");
        case A::invalid:
            return reply.reject("invalid_message");
        case A::unavailable:
            return reply.failed("channel_unavailable");
        case A::uncertain:
            break;
        }
        auto advice = ToolCallResult::FailureAdvice{
            "delivery_unknown",
            "Do not resend. Confirm delivery with the recipient first. The message ID alone is not a delivery receipt."};
        return reply.finish(
            {{"message_id", id},
             {"error_code", "delivery_unknown"},
             {"kind", "failed"},
             {"retry", "reconcile_first"}},
            {InvocationKind::failed, ir::Effect::unknown, execution::Retry::reconcile_first},
            transfer::move(advice));
    };
    // Reserve the owner continuation before performing any non-idempotent effect.
    auto prepare = NativeToolStart{
        [invoke = transfer::move(invoke)](ToolCallRequest req, NativeToolDone done) {
            done(invoke(transfer::move(req)));
        }};
    NativeToolSpec tool{ToolSchedule::serial,
                        {alias, description, transfer::move(schema)},
                        "op_channel_send_message",
                        "channel",
                        description,
                        {"active", "proactive", "telegram", "websocket", "peer"},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"send", "channel", "message"},
        .alias_action = {"send"},
        .objects = {"message", "messages"},
        .vocabulary = {"text", "notify", "notification", "deliver", "post"},
        .purpose = {"send", "ordinary", "text", "message", "through", "configured", "channel",
                    "endpoint"},
        .primary = {"send"}};
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    tool.discovery.emplace(NativeDiscovery{
        "channel",
        "operation",
        "channel",
        transfer::move(rank),
        {{"tags", tool.tags},
         {"execution",
          {{"effect_kind", "external_write"},
           {"idempotency", "non_idempotent"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when",
          "Use when you need to initiate a message on an attached, enabled endpoint; obtain the endpoint name from list_channel_endpoints."},
         {"do_not_use_when",
          "Do not use for the normal reply to the current turn, including a websocket peer turn: reply with the normal final response, or exactly [[peer_end]] when no peer reply is needed. Do not use for attachments, slash commands, channel management, or provider-specific target addressing."}}});
    return tool;
}
}
