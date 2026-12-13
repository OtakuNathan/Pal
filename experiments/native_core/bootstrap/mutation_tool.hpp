#pragma once
#include "tool_facet.hpp"
#include "../history/memory_mutation_facet.hpp"
#include <algorithm>
#include <pal_native/text_trim.hpp>

namespace pal::native_v1::bootstrap::mutation_tool {
namespace mutation = memory::mutation;

using Action = mutation::Action;
using Json = ir::Json;

// The wire schema uses omitted fields, not explicit nulls.
inline std::string title(std::string_view value) {
    std::string result;
    bool space = false;
    for (unsigned count = 0; !value.empty() && count < 96;) {
        if (auto width = text::space_width(value)) {
            space = !result.empty();
            value.remove_prefix(width);
            continue;
        }
        if (space) {
            if (++count == 96)
                break;
            result += ' ';
            space = false;
        }
        do {
            result += value.front();
            value.remove_prefix(1);
        } while (!value.empty() && (static_cast<unsigned char>(value.front()) & 0xc0) == 0x80);
        ++count;
    }
    return result;
}

inline std::optional<mutation::Request> prepare(std::string_view alias, Json args, std::string id) {
    if (!args.is_object() || id.empty())
        return {};
    bool write = alias == "remember_memory", correct = alias == "update_memory",
         erase = alias == "forget_memory";
    if (!write && !correct && !erase)
        return {};
    for (auto item = args.begin(); item != args.end(); ++item) {
        std::string_view key = item.key();
        if (!erase && key == "topics") {
            if (!item->is_array())
                return {};
            for (auto const& topic : *item)
                if (!topic.is_string())
                    return {};
        } else if (!erase && key == "star") {
            if (!item->is_object() || item->size() != 4)
                return {};
            for (auto field : {"situation", "task", "action", "result"}) {
                auto it = item->find(field);
                if (it == item->end() || !it->is_string() ||
                    text::strip(it->get<std::string>()).empty())
                    return {};
            }
        } else if (!item->is_string() ||
                   !((!write && key == "mem_ref") || (erase && key == "reason") ||
                     (correct && key == "content") ||
                     (write && (key == "kind" || key == "summary" || key == "search_text" ||
                                key == "source_event_id" || key == "task_id"))))
            return {};
    }
    auto ref = text::strip(args.value("mem_ref", std::string{}));
    if (!write && ref.empty())
        return {};
    if (erase)
        return mutation::Request{Action::check_forget, {}, Json(ref).dump()};
    auto summary = text::strip(args.value(write ? "summary" : "content", std::string{}));
    if (summary.empty())
        return {};
    Json payload = Json::object();
    Json dto = {{"mutation_id", std::move(id)}, {"summary", summary}};
    if (args.contains("topics"))
        dto["topics"] = std::move(args["topics"]);
    if (args.contains("star")) {
        payload = std::move(args["star"]);
        for (auto const& [field, value] : payload.items())
            dto[field + "_text"] = text::strip(value.get<std::string>());
    }
    if (write) {
        auto kind = args.value("kind", std::string{});
        auto search = text::strip(args.value("search_text", std::string{}));
        if (search.empty() || (kind != "fact" && kind != "case") ||
            (kind == "case") != args.contains("star"))
            return {};
        auto task = text::strip(args.value("task_id", std::string{}));
        if (!task.empty()) {
            dto["task_id"] = task;
            dto["scope"] = "task";
        }
        if (kind == "case" && !args.value("source_event_id", std::string{}).empty())
            payload["source_event_id"] = args["source_event_id"];
        dto["kind"] = kind;
        dto["title"] = title(summary);
        dto["search_text"] = search;
        dto["payload"] = std::move(payload);
    } else {
        if (ref.starts_with("fact:") && args.contains("star"))
            return {};
        dto["document_id"] = ref;
        dto["search_text"] = summary;
        dto["payload_patch"] = std::move(payload);
    }
    return mutation::Request{write ? Action::commit : Action::correct, {}, dto.dump()};
}

inline ToolFacetInvokeReply failure(ir::Effect effect, std::string code) {
    ToolFacetInvokeReply reply;
    reply.transport_ok = true;
    reply.status = "error";
    reply.provider_id = "builtin:memory";
    auto pending = effect == ir::Effect::unknown || effect == ir::Effect::applied;
    reply.receipt = InvocationReceipt{InvocationKind::failed, effect,
                                      pending ? execution::Retry::reconcile_first
                                              : execution::Retry::do_not_retry};
    reply.content =
        Json{
            {"ok", false},
            {"error",
             {{"code", code},
              {"retry", pending ? "reconcile_first" : "do_not_retry"},
              {"message",
               effect == ir::Effect::applied
                   ? "Memory change committed. Inspect the record and cleanup status before any further action."
               : pending ? "Memory outcome unconfirmed. Reconcile before retrying."
                         : "Memory change refused. Inspect the active provider."}}}}
            .dump();
    reply.structured_json = reply.content;
    return reply;
}

struct Work {
    mutation::Binding binding;
    mutation::Request request;
    ToolFacetInvokeReply execute() noexcept {
        using Evidence = mutation::Evidence;
        auto action = request.action;
        request.provider = binding.provider;
        auto ref = action == Action::check_forget ? Json::parse(request.payload, nullptr, false)
                                                  : Json(nullptr);
        auto result = binding.operation->invoke(std::move(request));
        if (result.provider != binding.provider || result.evidence == Evidence::unconfirmed)
            return failure(ir::Effect::unknown, "memory_unconfirmed");
        if (result.evidence == Evidence::not_started)
            return failure(ir::Effect::not_started, "memory_unavailable");
        if (result.evidence == Evidence::applied)
            return failure(ir::Effect::applied, "memory_receipt_lost");
        if (action == Action::check_forget) {
            if (!ref.is_string() || result.document != ref.get<std::string>() ||
                result.status != "ready")
                return failure(ir::Effect::not_started, "forget_not_ready");
            if (!binding.forget)
                return failure(ir::Effect::not_started, "forget_unavailable");
            auto erased = binding.forget(ref.dump());
            if (erased.evidence != Evidence::returned ||
                std::find(erased.rows.begin(), erased.rows.end(), result.document) ==
                    erased.rows.end()) {
                return failure(erased.evidence == Evidence::applied       ? ir::Effect::applied
                               : erased.evidence == Evidence::not_started ? ir::Effect::not_applied
                                                                          : ir::Effect::unknown,
                               "forget_catalogue_failed");
            }
            auto purged = binding.operation->invoke(
                {Action::purge, binding.provider, Json(erased.rows).dump()});
            if (purged.evidence != Evidence::returned || purged.provider != binding.provider ||
                purged.status != "ok")
                return failure(ir::Effect::applied, "forget_cleanup_failed");
            result.status = "ok";
            result.hit = result.metadata = R"({"deleted":true})";
        }
        bool ok = result.status == "ok";
        auto hit = Json::parse(result.hit, nullptr, false);
        auto meta = Json::parse(result.metadata, nullptr, false);
        if (!hit.is_object() || !meta.is_object() || (ok && result.document.empty()) ||
            (hit.contains("document_id") && hit["document_id"] != result.document))
            return failure(ok ? ir::Effect::applied : ir::Effect::unknown,
                           "memory_receipt_invalid");
        if (!ok && result.status != "conflict" && result.status != "invalid" &&
            result.status != "not_found" && result.status != "unavailable")
            return failure(ir::Effect::unknown, "memory_unconfirmed");
        hit.erase("document_id");
        if (!result.document.empty())
            hit["mem_ref"] = result.document;
        if (!meta.empty())
            hit["metadata"] = meta;
        std::string output = "Memory ";
        output += action == Action::commit    ? "commit"
                  : action == Action::correct ? "update"
                                              : "delete";
        output += " result:\nstatus: " + result.status + "\nprovider_id: " + binding.provider;
        if (!result.document.empty())
            output += "\nmem_ref: " + result.document;
        for (auto key : {"reason", "warning"}) {
            auto it = meta.find(key);
            if (it != meta.end() && it->is_string())
                output += "\n" + std::string(key) + ": " + it->get<std::string>();
        }
        if (auto it = meta.find("successors"); it != meta.end() && it->is_array() && !it->empty()) {
            std::string sep = "\nsuccessors: ";
            for (auto const& entry : *it)
                if (entry.is_string()) {
                    output += sep + entry.get<std::string>();
                    sep = ", ";
                }
        }
        for (auto key :
             {"replayed", "deduplicated", "deleted", "forgotten", "changed", "no_changes"}) {
            auto it = meta.find(key);
            if (it != meta.end() && it->is_boolean())
                output += "\n" + std::string(key) + ": " + (it->get<bool>() ? "True" : "False");
        }
        ToolFacetInvokeReply reply;
        reply.ok = ok;
        reply.transport_ok = true;
        reply.provider_id = "builtin:memory";
        reply.status = result.status;
        reply.content = std::move(output);
        reply.structured_json = hit.dump();
        reply.receipt = ok ? InvocationReceipt{InvocationKind::complete, ir::Effect::applied}
                           : InvocationReceipt{InvocationKind::failed, ir::Effect::not_applied,
                                               execution::Retry::do_not_retry};
        return reply;
    }
};
}
