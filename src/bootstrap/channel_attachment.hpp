#pragma once
#include "builtin_tool_reply.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "channel_send.hpp"
#include "local_resident_text.hpp"

namespace pal::native_v1::bootstrap::channel_send {
using ChannelAccess = lease::access::shared_access<LocalResidentTextChannel const>;
struct AttachmentReply {
    std::string call;
    NativeToolDone done;
    void finish(Json payload, InvocationReceipt receipt) const {
        std::optional<BuiltinToolReply::Advice> advice;
        std::optional<std::string> display;
        if (receipt.kind == InvocationKind::complete)
            display.emplace(
                "Queued attachment for delivery: " + payload["file_name"].get<std::string>() + ".");
        else {
            auto code = payload["error_code"].get<std::string>();
            if (code == "attachment_too_large")
                advice.emplace(ToolCallResult::FailureAdvice{
                    code, "Reduce the attachment size or split the file before sending."});
            else if (code == "invalid_attachment")
                advice.emplace(ToolCallResult::FailureAdvice{
                    code, "Check the file and its attachment metadata before sending."});
            else if (code == "delivery_unknown")
                advice.emplace(ToolCallResult::FailureAdvice{
                    code,
                    "Confirm receipt with the recipient before sending again. An attachment ID alone does not prove delivery."});
        }
        done(BuiltinToolReply{"builtin:channel", call, "send_channel_attachment"}.structured(
            receipt, payload.dump(), transfer::move(display), transfer::move(advice)));
    }
    void reject(std::string code, std::string_view detail) const {
        finish(
            {{"error_code", code},
             {"reason", detail.empty() ? std::string_view(code) : detail},
             {"kind", "rejected"},
             {"retry", "correct_input"}},
            {InvocationKind::rejected, ir::Effect::not_started, execution::Retry::correct_input});
    }
    void reject(std::string code) const {
        return reject(transfer::move(code), {});
    }

    void fail(std::string code) const {
        finish({{"error_code", code}, {"kind", "failed"}, {"retry", "safe"}},
               {InvocationKind::failed, ir::Effect::not_started, execution::Retry::safe});
    }
    void deliver(ChannelAccess owner, std::string turn, PreparedAttachment result) const {
        if (auto* fault = std::get_if<AttachmentFailure>(&result)) {
            using F = AttachmentFailure;
            switch (*fault) {
            case F::inactive:
                return reject("turn_not_active");
            case F::missing:
                return reject("file_not_found");
            case F::invalid:
                return reject("invalid_path");
            case F::io:
                return fail("attachment_io_failed");
            case F::crypto:
                return fail("attachment_digest_failed");
            case F::changed:
                return fail("attachment_changed");
            case F::worker:
                return fail("attachment_worker_unavailable");
            }
            return fail("attachment_preparation_failed");
        }
        auto id = message_id();
        if (id.empty())
            return fail("attachment_id_unavailable");
        auto file = std::get<TaskAttachment>(transfer::move(result));
        Json data = {{"attachment_id", id},
                     {"path", file.path},
                     {"file_name", file.name},
                     {"mime_type", file.mime}};
        switch (owner->send_attachment(transfer::move(turn), id, transfer::move(file))) {
        case LocalDeliveryCode::ok:
            return finish(transfer::move(data), {InvocationKind::complete, ir::Effect::applied});
        case LocalDeliveryCode::wrong_route:
            return reject("attachment_not_supported");
        case LocalDeliveryCode::invalid_frame:
            return reject("invalid_attachment");
        case LocalDeliveryCode::frame_limit:
            return reject("attachment_too_large");
        case LocalDeliveryCode::busy:
            return fail("channel_busy");
        default:
            return finish(
                {{"attachment_id", id},
                 {"error_code", "delivery_unknown"},
                 {"kind", "failed"},
                 {"retry", "reconcile_first"}},
                {InvocationKind::failed, ir::Effect::unknown, execution::Retry::reconcile_first});
        }
    }
};
inline NativeToolSpec attachment(ChannelAccess owner) {
    std::string alias = "send_channel_attachment";
    auto description =
        "Send a local file attachment back to the channel that started the current turn.";
    ir::Json schema{
        {"type", "object"},
        {"additionalProperties", false},
        {"required", Json::array({"path"})},
        {"properties",
         {{"path",
           {{"type", "string"}, {"description", "Local filesystem path to the file to send."}}},
          {"file_name", {{"type", "string"}, {"description", "Optional display filename."}}},
          {"mime_type", {{"type", "string"}, {"description", "Optional MIME type hint."}}},
          {"caption",
           {{"type", "string"},
            {"description", "Optional caption to send with the attachment."}}}}}};
    auto prepare = NativeToolStart{[owner](ToolCallRequest request, NativeToolDone done) {
        AttachmentReply reply{std::exchange(request.call_id, {}), transfer::move(done)};
        auto* args = &request.arguments;
        for (auto it = args->begin(); it != args->end(); ++it) {
            if (it.key() != "path" && it.key() != "file_name" && it.key() != "mime_type" &&
                it.key() != "caption")
                return reply.reject(
                    "invalid_arguments",
                    "unexpected argument; accepted fields: path, file_name, mime_type, caption");
            if (!it->is_string())
                return reply.reject("invalid_arguments", it.key() + " must be a string");
            if (it->get_ptr<std::string const*>()->find('\0') != std::string::npos)
                return reply.reject("invalid_arguments", it.key() + " must not contain NUL");
        }
        if (!args->contains("path"))
            return reply.reject("path_required", "path is required");
        auto path = text::strip(args->value("path", std::string{}));
        if (path.empty())
            return reply.reject("path_required", "path must not be blank");
        TaskAttachment file{transfer::move(path),
                            text::strip(args->value("file_name", std::string{})),
                            text::strip(args->value("mime_type", std::string{})),
                            args->value("caption", std::string{}),
                            {}};
        owner->prepare_attachment(request.turn_id, transfer::move(file),
                                  [owner, turn = request.turn_id,
                                   reply = transfer::move(reply)](PreparedAttachment result) {
                                      reply.deliver(owner, turn, transfer::move(result));
                                  });
    }};
    NativeToolSpec tool{ToolSchedule::serial,
                        {alias, description, transfer::move(schema)},
                        "op_channel_send_attachment",
                        "channel",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"send", "channel", "attachment"},
        .alias_action = {"send"},
        .objects = {"attachment", "attachments", "file", "files", "image", "images", "document",
                    "documents", "photo", "photos", "picture", "pictures", "audio", "video", "pdf",
                    "artifact", "artifacts"},
        .vocabulary = {"upload", "deliver", "share", "return"},
        .purpose = {"send", "local", "file", "attachment", "back", "channel", "started", "current",
                    "turn"},
        .primary = {"send"},
        .intents = {{{"send", "attachment", "file", "current", "conversation"}, {"send"}},
                    {{"return", "generated", "image", "user"}, {"return"}},
                    {{"发送", "文件", "附件", "当前", "会话"}, {"发送"}}}};
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    for (std::size_t i = 0; i < rank.intents.size(); ++i)
        rank.intent_doc.insert(rank.intent_doc.end(), rank.intents[i].words.begin(),
                               rank.intents[i].words.end());
    tool.discovery.emplace(NativeDiscovery{
        "channel",
        "operation",
        "channel",
        transfer::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "external_write"},
           {"idempotency", "non_idempotent"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when",
          "The user asked for a generated file (image, document, code) to be sent back through the channel."},
         {"do_not_use_when",
          "For an ordinary text reply to the current turn, respond normally without a sending tool. Use send_channel_message only for a separate initiated text delivery. Writing a local file (use write_file)."}}});
    return tool;
}
}
