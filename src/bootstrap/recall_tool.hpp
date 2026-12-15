#pragma once
#include "tool_facet.hpp"
#include "../history/memory_recall.hpp"

namespace pal::native_v1::bootstrap::recall_tool {
namespace recall = memory::recall;

// Match the strict registration schema, including omission-only fields.
inline std::optional<recall::Input> decode(ir::Json args) {
    if (!args.is_object())
        return {};
    recall::Input input{};
    for (auto item = args.begin(); item != args.end(); ++item) {
        std::string_view key = item.key();
        if (key == "limit") {
            if (!item->is_number_integer() || *item < 1 || *item > 10)
                return {};
            input.limit = item->get<int>();
        } else if (key == "queries" || key == "topic_scope") {
            if (!item->is_array())
                return {};
            for (auto const& value : *item) {
                if (!value.is_string())
                    return {};
                (key == "queries" ? input.queries : input.topic_scope)
                    .push_back(value.get<std::string>());
            }
        } else if ((key == "mem_ref" || key == "provider_id") && item->is_null()) {
            continue;
        } else {
            if (!item->is_string())
                return {};
            auto value = item->get<std::string>();
            if (key == "mem_ref") {
                if (!(value.starts_with("fact:") || value.starts_with("case:")) ||
                    value.size() <= 5 || value.find('\n') != std::string::npos)
                    return {};
                input.mem_ref = std::move(value);
            } else if (key == "provider_id") {
                input.provider = text::strip(std::move(value));
                if (input.provider.empty())
                    return {};
            } else if (key == "task_id")
                input.task_id = std::move(value);
            else if (key == "view" && (value == "origin" || value == "summary"))
                input.view = std::move(value);
            else if (key == "kind" && (value == "fact" || value == "case"))
                input.kind = std::move(value);
            else
                return {};
        }
    }
    return input;
}

struct Work {
    std::unique_ptr<recall::Operation> operation;
    recall::Query query;
    struct Reply final : recall::Reply {
        recall::Query input;
        ToolReplyOwner owner;
        Reply(recall::Query request, ToolReplyOwner port)
            : input(std::move(request)), owner(std::move(port)) {}
        void finish(recall::FacetReply response) noexcept override {
            owner->finish(project(std::move(input), std::move(response)));
        }
    };
    void start(uv_loop_s& loop, ToolReplyOwner port) noexcept {
        auto reply = std::unique_ptr<Reply>(new (std::nothrow) Reply(query, std::move(port)));
        if (reply)
            operation->start(loop, std::move(query), std::move(reply));
    }
    static ToolFacetInvokeReply project(recall::Query query, recall::FacetReply response) noexcept {
        auto result = recall::project(std::move(query), std::move(response));
        ToolFacetInvokeReply reply;
        reply.provider_id = "builtin:memory";
        reply.transport_ok = true;
        reply.ok = result.code == recall::Code::ok;
        if (reply.ok) {
            reply.status = "ok";
            reply.content = std::move(result.text);
            reply.structured_json = std::move(result.structured);
            reply.receipt = InvocationReceipt{InvocationKind::complete, ir::Effect::none};
        } else {
            reply.status = "error";
            auto code = result.code == recall::Code::provider_refused ? "provider_refused"
                                                                      : "invalid_receipt";
            reply.content =
                ir::Json{
                    {"ok", false},
                    {"error",
                     {{"code", code},
                      {"message", "Memory recall failed. Inspect memory health before retrying."},
                      {"retry", "do_not_retry"}}}}
                    .dump();
            reply.structured_json = reply.content;
            reply.receipt = InvocationReceipt{InvocationKind::failed, ir::Effect::none,
                                              execution::Retry::do_not_retry};
        }
        return reply;
    }
};
}
