#pragma once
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
inline NativeToolSpec declaration(Send send) {
    NativeToolSpec tool;
    tool.definition.name = "send_channel_message";
    tool.canonical = "op_channel_send_message";
    tool.domain = "channel";
    tool.mode = execution::Mode::indirect;
    tool.definition.description = tool.summary =
        "Send an ordinary text message through a configured channel endpoint.";
    tool.definition.input_schema = {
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
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"send", "channel", "message"};
    rank.alias_action = rank.primary = {"send"};
    rank.objects = {"message", "messages"};
    rank.vocabulary = {"text", "notify", "notification", "deliver", "post"};
    rank.domain_base = rank.purpose = {"send",    "ordinary",   "text",    "message",
                                       "through", "configured", "channel", "endpoint"};
    tool.tags = {"active", "proactive", "telegram", "websocket", "peer"};
    tool.discovery = NativeDiscovery{
        "channel",
        "operation",
        "channel",
        std::move(rank),
        {{"tags", tool.tags},
         {"execution",
          {{"effect_kind", "external_write"},
           {"idempotency", "non_idempotent"},
           {"lifecycle_access", "shared"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when",
          "Use when you need to initiate a message on an attached, enabled endpoint; obtain the endpoint name from list_channel_endpoints."},
         {"do_not_use_when",
          "Do not use for the normal reply to the current turn, including a websocket peer turn: reply with the normal final response, or exactly [[peer_end]] when no peer reply is needed. Do not use for attachments, slash commands, channel management, or provider-specific target addressing."}}};
    auto invoke = [send = std::move(send)](ToolCallRequest req) -> ToolCallOutcome {
        ToolCallResult out;
        out.provider_id = "builtin:channel";
        auto& result = out.result.value;
        result.call_id = std::move(req.call_id);
        result.name = "send_channel_message";
        std::string name;
        auto finish = [&](Json payload, InvocationReceipt receipt) -> ToolCallOutcome {
            if (!name.empty())
                payload["channel_id"] = name;
            result.ok = receipt.kind == InvocationKind::complete;
            result.status = result.ok ? "ok" : "error";
            result.effect = receipt.effect;
            result.content = payload.dump();
            out.result.structured_json = result.content;
            out.receipt = receipt;
            return std::move(out);
        };
        auto reject = [&](std::string code) {
            return finish({{"error_code", code},
                           {"reason", code},
                           {"kind", "rejected"},
                           {"retry", "correct_input"}},
                          {InvocationKind::rejected, ir::Effect::not_started,
                           execution::Retry::correct_input});
        };
        auto failed = [&](std::string code) {
            return finish(
                {{"error_code", code}, {"kind", "failed"}, {"retry", "safe"}},
                {InvocationKind::failed, ir::Effect::not_started, execution::Retry::safe});
        };
        auto& args = req.arguments;
        if (args.size() != 2 || !args.contains("name") || !args["name"].is_string() ||
            !args.contains("message") || !args["message"].is_string())
            return reject("invalid_arguments");
        name = text::strip(args["name"].get<std::string>());
        if (name.empty())
            return reject("channel_name_required");
        auto body = args["message"].get<std::string>();
        if (body.find('\0') != body.npos || name.find('\0') != name.npos)
            return reject("invalid_arguments");
        auto trimmed = text::strip(body);
        if (trimmed.empty())
            return reject("message_required");
        if (trimmed.starts_with('/'))
            return reject("slash_command_not_allowed");
        auto id = message_id();
        if (id.empty())
            return failed("message_id_unavailable");
        using A = channel::MessageAdmission;
        switch (send({std::move(req.turn_id), name, id, std::move(body)})) {
        case A::accepted:
            return finish({{"message_id", id}, {"status", "accepted"}},
                          {InvocationKind::complete, ir::Effect::applied});
        case A::missing:
            return reject("channel_not_found");
        case A::disabled:
            return reject("channel_disabled");
        case A::unsupported:
            return reject("active_send_unsupported");
        case A::peer_reply:
            return reject("peer_reply_must_use_final");
        case A::busy:
            return failed("channel_busy");
        case A::invalid:
            return reject("invalid_message");
        case A::unavailable:
            return failed("channel_unavailable");
        case A::uncertain:
            break;
        }
        return finish(
            {{"message_id", id},
             {"error_code", "delivery_unknown"},
             {"kind", "failed"},
             {"retry", "reconcile_first"}},
            {InvocationKind::failed, ir::Effect::unknown, execution::Retry::reconcile_first});
    };
    // Reserve the owner continuation before performing any non-idempotent effect.
    tool.handler =
        NativeToolStart{[invoke = std::move(invoke)](ToolCallRequest req, NativeToolDone done) {
            done(invoke(std::move(req)));
        }};
    return tool;
}
}
