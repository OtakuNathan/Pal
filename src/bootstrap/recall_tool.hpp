#pragma once
#include <pal_native/transfer.hpp>
#include <pal_native/storage/owner.hpp>

#include "tool_facet.hpp"
#include "../history/memory_recall.hpp"

namespace pal::native_v1::bootstrap::recall_tool {
namespace recall = memory::recall;

// Match the strict registration schema, including omission-only fields.
inline ir::Result<recall::Input> decode(ir::Json args) {
    auto invalid = [](std::string_view detail) { return ir::Error{ir::ErrorKind::schema, detail}; };
    if (!args.is_object())
        return invalid("arguments must be a JSON object");
    recall::Input input{};
    for (auto item = args.begin(); item != args.end(); ++item) {
        std::string_view key = item.key();
        if (key == "limit") {
            if (!item->is_number_integer() || *item < 1 || *item > 10)
                return invalid("limit must be an integer from 1 to 10");
            input.limit = item->get<int>();
        } else if (key == "queries" || key == "topic_scope") {
            auto expected = key == "queries" ? "queries must be an array of strings"
                                             : "topic_scope must be an array of strings";
            if (!item->is_array())
                return invalid(expected);
            auto* values = key == "queries" ? &input.queries : &input.topic_scope;
            for (auto value = item->begin(); value != item->end(); ++value) {
                if (!value->is_string())
                    return invalid(expected);
                values->push_back(value->get<std::string>());
            }
        } else if ((key == "mem_ref" || key == "provider_id") && item->is_null()) {
            continue;
        } else if (key == "mem_ref") {
            if (!item->is_string())
                return invalid("mem_ref must be a fact: or case: reference, or null");
            auto value = item->get<std::string>();
            if (!(value.starts_with("fact:") || value.starts_with("case:")) || value.size() <= 5 ||
                value.find('\n') != std::string::npos)
                return invalid(
                    "mem_ref must be a nonempty fact: or case: reference without newlines");
            input.mem_ref.assign(transfer::move(value));
        } else if (key == "provider_id") {
            if (!item->is_string())
                return invalid("provider_id must be a nonblank string or null");
            input.provider.assign(text::strip(item->get<std::string>()));
            if (input.provider.empty())
                return invalid("provider_id must be a nonblank string or null");
        } else if (key == "task_id") {
            if (!item->is_string())
                return invalid("task_id must be a string");
            input.task_id.assign(item->get<std::string>());
        } else if (key == "view") {
            if (!item->is_string() || (*item != "origin" && *item != "summary"))
                return invalid("view must be origin or summary");
            input.view.assign(item->get<std::string>());
        } else if (key == "kind") {
            if (!item->is_string() || (*item != "fact" && *item != "case"))
                return invalid("kind must be fact or case");
            input.kind.emplace(item->get<std::string>());
        } else {
            return invalid(
                "unexpected argument; accepted fields: queries, topic_scope, limit, mem_ref, provider_id, task_id, view, kind");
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
            : input(transfer::move(request)), owner(transfer::move(port)) {}
        void finish(recall::FacetReply response) noexcept override {
            owner->finish(project(std::exchange(input, {}), transfer::move(response)));
        }
    };
    void start(uv_loop_s* loop, ToolReplyOwner port) noexcept {
        auto reply = storage::try_owner<Reply>(query, transfer::move(port));
        if (reply)
            operation->start(loop, std::exchange(query, {}), transfer::move(reply));
    }
    static ToolFacetInvokeReply project(recall::Query query, recall::FacetReply response) noexcept {
        auto result = recall::project(transfer::move(query), transfer::move(response));
        if (result.code == recall::Code::ok)
            return {.transport_ok = true,
                    .ok = true,
                    .status = "ok",
                    .content = std::exchange(result.text, {}),
                    .structured_json = transfer::move(result).structured,
                    .provider_id = "builtin:memory",
                    .receipt = InvocationReceipt{InvocationKind::complete, ir::Effect::none}};
        auto code =
            result.code == recall::Code::provider_refused ? "provider_refused" : "invalid_receipt";
        auto content =
            ir::Json{{"ok", false},
                     {"error",
                      {{"code", code},
                       {"message", "Memory recall failed. Inspect memory health before retrying."},
                       {"retry", "do_not_retry"}}}}
                .dump();
        return {.transport_ok = true,
                .ok = false,
                .status = "error",
                .content = content,
                .structured_json = transfer::move(content),
                .provider_id = "builtin:memory",
                .receipt = InvocationReceipt{InvocationKind::failed, ir::Effect::none,
                                             execution::Retry::do_not_retry}};
    }
};
}
