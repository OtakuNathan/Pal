#pragma once
#include <pal_native/transfer.hpp>
#include <pal_native/json_write.hpp>

#include "tool_facet.hpp"
#include "../history/memory_mutation_facet.hpp"
#include <algorithm>
#include <pal_native/text_trim.hpp>
#include <variant>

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

struct InvalidArguments {
    std::string diagnostic;
};
using Prepared = std::variant<mutation::Request, InvalidArguments>;

inline Prepared prepare(std::string_view alias, Json args, std::string id) {
    if (!args.is_object())
        return InvalidArguments{"expected an argument object"};
    if (id.empty())
        return InvalidArguments{"missing mutation identifier"};
    bool write = alias == "remember_memory", correct = alias == "update_memory",
         erase = alias == "forget_memory";
    if (!write && !correct && !erase)
        return InvalidArguments{"unsupported memory mutation tool"};
    for (auto item = args.begin(); item != args.end(); ++item) {
        std::string_view key = item.key();
        if (!erase && key == "topics") {
            if (!item->is_array())
                return InvalidArguments{"topics must be an array of strings"};
            for (std::size_t i = 0; i < item->size(); ++i)
                if (!(*item)[i].is_string())
                    return InvalidArguments{"topics[" + std::to_string(i) + "] must be a string"};
        } else if (!erase && key == "star") {
            // Validate the record-kind constraint before inspecting STAR fields.
            continue;
        } else if ((!write && key == "mem_ref") || (erase && key == "reason") ||
                   (correct && key == "content") ||
                   (write && (key == "kind" || key == "summary" || key == "search_text" ||
                              key == "source_event_id" || key == "task_id"))) {
            if (!item->is_string())
                return InvalidArguments{std::string(key) + " must be a string"};
        } else {
            // Do not echo caller-provided keys or values in diagnostics.
            return InvalidArguments{
                write
                    ? "unexpected argument; allowed fields: kind, summary, search_text, source_event_id, task_id, topics, star"
                : correct ? "unexpected argument; allowed fields: mem_ref, content, topics, star"
                          : "unexpected argument; allowed fields: mem_ref, reason"};
        }
    }
    auto ref = text::strip(args.value("mem_ref", std::string{}));
    if (!write && ref.empty())
        return InvalidArguments{"mem_ref is required and must not be blank"};
    if (erase)
        return mutation::Request{Action::check_forget, {}, Json(ref).dump()};
    auto summary = text::strip(args.value(write ? "summary" : "content", std::string{}));
    if (summary.empty())
        return InvalidArguments{write ? "summary is required and must not be blank"
                                      : "content is required and must not be blank"};
    auto kind = args.value("kind", std::string{});
    auto search = text::strip(args.value("search_text", std::string{}));
    if (write) {
        if (kind != "fact" && kind != "case")
            return InvalidArguments{"kind is required and must be fact or case"};
        if (search.empty())
            return InvalidArguments{"search_text is required and must not be blank"};
        if (kind == "case" && !args.contains("star"))
            return InvalidArguments{"star is required when kind is case"};
        if (kind == "fact" && args.contains("star"))
            return InvalidArguments{"star is not allowed when kind is fact; omit star"};
    } else if (ref.starts_with("fact:") && args.contains("star")) {
        return InvalidArguments{"star is not allowed for a fact: mem_ref; omit star"};
    }
    if (auto star = args.find("star"); star != args.end()) {
        if (!star->is_object())
            return InvalidArguments{"star must be an object"};
        for (auto field : {"situation", "task", "action", "result"}) {
            auto it = star->find(field);
            if (it == star->end() || !it->is_string() ||
                text::strip(*it->get_ptr<std::string const*>()).empty())
                return InvalidArguments{std::string("star.") + field +
                                        " is required and must be a nonblank string"};
        }
        if (star->size() != 4)
            return InvalidArguments{
                "star contains an unexpected field; allowed fields: situation, task, action, result"};
    }
    Json dto = {{"mutation_id", transfer::move(id)}, {"summary", summary}};
    if (args.contains("topics"))
        wire_json::put(&dto, "topics", std::exchange(args["topics"], nullptr));
    auto payload = args.contains("star") ? std::exchange(args["star"], nullptr) : Json::object();
    for (auto entry = payload.begin(); entry != payload.end(); ++entry)
        wire_json::put(&dto, entry.key() + "_text", text::strip(entry->get<std::string>()));
    if (write) {
        auto task = text::strip(args.value("task_id", std::string{}));
        if (!task.empty()) {
            wire_json::put(&dto, "task_id", task);
            wire_json::put(&dto, "scope", "task");
        }
        if (kind == "case" && !args.value("source_event_id", std::string{}).empty())
            wire_json::put(&payload, "source_event_id", args["source_event_id"]);
        wire_json::put(&dto, "kind", kind);
        wire_json::put(&dto, "title", title(summary));
        wire_json::put(&dto, "search_text", search);
        wire_json::put(&dto, "payload", transfer::move(payload));
    } else {
        wire_json::put(&dto, "document_id", ref);
        wire_json::put(&dto, "search_text", summary);
        wire_json::put(&dto, "payload_patch", transfer::move(payload));
    }
    return mutation::Request{write ? Action::commit : Action::correct, {}, dto.dump()};
}

inline ToolFacetInvokeReply failure(ir::Effect effect, std::string code) {
    auto pending = effect == ir::Effect::unknown || effect == ir::Effect::applied;
    auto receipt = InvocationReceipt{InvocationKind::failed, effect,
                                     pending ? execution::Retry::reconcile_first
                                             : execution::Retry::do_not_retry};
    auto content =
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
    return {.transport_ok = true,
            .status = "error",
            .content = content,
            .structured_json = transfer::move(content),
            .provider_id = "builtin:memory",
            .receipt = receipt};
}

struct Work {
    mutation::Binding binding;
    mutation::Request request;
    ToolFacetInvokeReply execute() noexcept {
        using Evidence = mutation::Evidence;
        auto action = request.action;
        request.provider.assign(binding.provider);
        auto ref = action == Action::check_forget ? Json::parse(request.payload, nullptr, false)
                                                  : Json(nullptr);
        auto result = binding.operation->invoke(std::exchange(request, {}));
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
            result.status.assign("ok");
            result.hit.assign(R"({"deleted":true})");
            result.metadata.assign(result.hit);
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
            wire_json::put(&hit, "mem_ref", result.document);
        if (!meta.empty())
            wire_json::put(&hit, "metadata", meta);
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
            for (auto entry = it->begin(); entry != it->end(); ++entry)
                if (entry->is_string()) {
                    output += sep + entry->get<std::string>();
                    sep.assign(", ");
                }
        }
        for (auto key :
             {"replayed", "deduplicated", "deleted", "forgotten", "changed", "no_changes"}) {
            auto it = meta.find(key);
            if (it != meta.end() && it->is_boolean())
                output += "\n" + std::string(key) + ": " + (it->get<bool>() ? "True" : "False");
        }
        auto receipt = ok ? InvocationReceipt{InvocationKind::complete, ir::Effect::applied}
                          : InvocationReceipt{InvocationKind::failed, ir::Effect::not_applied,
                                              execution::Retry::do_not_retry};
        return {.transport_ok = true,
                .ok = ok,
                .status = transfer::move(result).status,
                .content = transfer::move(output),
                .structured_json = hit.dump(),
                .provider_id = "builtin:memory",
                .receipt = receipt};
    }
};
}
