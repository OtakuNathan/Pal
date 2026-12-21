#pragma once
#include "channel_send.hpp"
#include "local_resident_text.hpp"

namespace pal::native_v1::bootstrap::channel_send {
using ChannelAccess = lease::access::shared_access<LocalResidentTextChannel const>;
struct AttachmentReply {
    std::string call;
    NativeToolDone done;
    void finish(Json payload, InvocationReceipt receipt) const {
        ToolCallResult out;
        out.provider_id = "builtin:channel";
        auto& result = out.result.value;
        result.call_id = call;
        result.name = "send_channel_attachment";
        result.ok = receipt.kind == InvocationKind::complete;
        result.status = result.ok ? "ok" : "error";
        result.effect = receipt.effect;
        result.content = payload.dump();
        out.result.structured_json = result.content;
        if (result.ok)
            result.content =
                "Queued attachment for delivery: " + payload["file_name"].get<std::string>() + ".";
        if (!result.ok) {
            auto code = payload["error_code"].get<std::string>();
            if (code == "attachment_too_large")
                out.failure_advice = ToolCallResult::FailureAdvice{
                    code, "Reduce the attachment size or split the file before sending."};
            else if (code == "invalid_attachment")
                out.failure_advice = ToolCallResult::FailureAdvice{
                    code, "Check the file and its attachment metadata before sending."};
            else if (code == "delivery_unknown")
                out.failure_advice = ToolCallResult::FailureAdvice{
                    code,
                    "Confirm receipt with the recipient before sending again. An attachment ID alone does not prove delivery."};
        }
        out.receipt = receipt;
        done(std::move(out));
    }
    void reject(std::string code, std::string_view detail = {}) const {
        finish(
            {{"error_code", code},
             {"reason", detail.empty() ? std::string_view(code) : detail},
             {"kind", "rejected"},
             {"retry", "correct_input"}},
            {InvocationKind::rejected, ir::Effect::not_started, execution::Retry::correct_input});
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
        auto file = std::get<TaskAttachment>(std::move(result));
        Json data = {{"attachment_id", id},
                     {"path", file.path},
                     {"file_name", file.name},
                     {"mime_type", file.mime}};
        switch (owner->send_attachment(std::move(turn), id, std::move(file))) {
        case LocalDeliveryCode::ok:
            return finish(std::move(data), {InvocationKind::complete, ir::Effect::applied});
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
    NativeToolSpec tool;
    tool.definition.name = "send_channel_attachment";
    tool.canonical = "op_channel_send_attachment";
    tool.domain = "channel";
    tool.mode = execution::Mode::indirect;
    tool.definition.description = tool.summary =
        "Send a local file attachment back to the channel that started the current turn.";
    tool.definition.input_schema = {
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
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"send", "channel", "attachment"};
    rank.alias_action = rank.primary = {"send"};
    rank.objects = {"attachment", "attachments", "file",  "files",    "image",    "images",
                    "document",   "documents",   "photo", "photos",   "picture",  "pictures",
                    "audio",      "video",       "pdf",   "artifact", "artifacts"};
    rank.vocabulary = {"upload", "deliver", "share", "return"};
    rank.domain_base = rank.purpose = {"send",    "local",   "file",    "attachment", "back",
                                       "channel", "started", "current", "turn"};
    rank.intents = {{{"send", "attachment", "file", "current", "conversation"}, {"send"}},
                    {{"return", "generated", "image", "user"}, {"return"}},
                    {{"发送", "文件", "附件", "当前", "会话"}, {"发送"}}};
    for (auto const& intent : rank.intents)
        rank.intent_doc.insert(rank.intent_doc.end(), intent.words.begin(), intent.words.end());
    tool.discovery = NativeDiscovery{
        "channel",
        "operation",
        "channel",
        std::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "external_write"},
           {"idempotency", "non_idempotent"},
           {"lifecycle_access", "shared"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when",
          "The user asked for a generated file (image, document, code) to be sent back through the channel."},
         {"do_not_use_when",
          "For an ordinary text reply to the current turn, respond normally without a sending tool. Use send_channel_message only for a separate initiated text delivery. Writing a local file (use write_file)."}}};
    tool.handler = NativeToolStart{[owner](ToolCallRequest request, NativeToolDone done) {
        AttachmentReply reply{std::move(request.call_id), std::move(done)};
        auto& args = request.arguments;
        for (auto it = args.begin(); it != args.end(); ++it) {
            if (it.key() != "path" && it.key() != "file_name" && it.key() != "mime_type" &&
                it.key() != "caption")
                return reply.reject(
                    "invalid_arguments",
                    "unexpected argument; accepted fields: path, file_name, mime_type, caption");
            if (!it->is_string())
                return reply.reject("invalid_arguments", it.key() + " must be a string");
            if (it->get_ref<std::string const&>().find('\0') != std::string::npos)
                return reply.reject("invalid_arguments", it.key() + " must not contain NUL");
        }
        if (!args.contains("path"))
            return reply.reject("path_required", "path is required");
        auto path = text::strip(args.value("path", std::string{}));
        if (path.empty())
            return reply.reject("path_required", "path must not be blank");
        TaskAttachment file{std::move(path),
                            text::strip(args.value("file_name", std::string{})),
                            text::strip(args.value("mime_type", std::string{})),
                            args.value("caption", std::string{}),
                            {}};
        owner->prepare_attachment(
            request.turn_id, std::move(file),
            [owner, turn = request.turn_id, reply = std::move(reply)](PreparedAttachment result) {
                reply.deliver(owner, turn, std::move(result));
            });
    }};
    return tool;
}
}
