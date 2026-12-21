#pragma once
#include "memory_review_control.hpp"
#include "tool_facet.hpp"
namespace pal::native_v1::bootstrap::memory_commit {
using Json = ir::Json;
inline NativeToolSpec declaration(std::function<Enqueue(std::string, CommitDone)> start) {
    NativeToolSpec tool;
    tool.definition.name = "commit_memory_candidates";
    tool.canonical = "op_memory_commit_candidates";
    tool.domain = "memory";
    tool.mode = execution::Mode::indirect;
    tool.definition.description = tool.summary =
        "Commit a memory batch already authorized by the user's final review action.";
    tool.definition.input_schema = {
        {"type", "object"},
        {"additionalProperties", false},
        {"required", {"batch_id"}},
        {"properties",
         {{"batch_id",
           {{"type", "string"},
            {"description",
             "Exact batch_id returned by /memory_review or its review card; requires the user’s final batch-submit authorization."}}}}}};
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"commit", "memory", "candidates"};
    rank.alias_action = rank.primary = {"commit"};
    rank.objects = {"candidate", "candidates"};
    rank.domain_base =
        rank.purpose = {"commit", "a",    "memory", "batch", "already", "authorized", "by",
                        "the",    "user", "s",      "final", "review",  "action"};
    tool.discovery = NativeDiscovery{
        "memory",
        "operation",
        "",
        std::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "external_write"},
           {"idempotency", "non_idempotent"},
           {"lifecycle_access", "shared"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when", "Retrying a previously authorized memory candidate batch."},
         {"do_not_use_when",
          "Candidates have not received the user's final batch approval. Use the review UI."}}};
    tool.handler = NativeToolStart{[start = std::move(start)](ToolCallRequest request,
                                                              NativeToolDone done) {
        enum class Origin { arguments, review };
        auto finish = [call = std::move(request.call_id),
                       done = std::move(done)](CommitReply reply, Origin origin = Origin::review) {
            ToolCallResult out;
            out.provider_id = "builtin:memory";
            auto& result = out.result.value;
            result.call_id = call;
            result.name = "commit_memory_candidates";
            result.ok = reply.code == CommitCode::complete;
            result.status = result.ok ? "ok" : "error";
            bool rejected = reply.code == CommitCode::rejected;
            result.effect = result.ok                             ? ir::Effect::applied
                            : reply.code == CommitCode::uncertain ? ir::Effect::unknown
                                                                  : ir::Effect::not_started;
            if (result.ok) {
                out.result.structured_json = reply.text;
                result.content = "Memory review batch commit:\n" + reply.text;
                out.receipt = InvocationReceipt{InvocationKind::complete, *result.effect};
            } else {
                auto error = Json{
                    {"error_code", origin == Origin::arguments           ? "invalid_arguments"
                                   : rejected                            ? "invalid"
                                   : reply.code == CommitCode::uncertain ? "settlement_unconfirmed"
                                                                         : "review_unavailable"},
                    {"kind", rejected ? "rejected" : "failed"},
                    {"effect", reply.code == CommitCode::uncertain ? "unknown" : "not_started"},
                    {"retry", rejected ? "correct_input" : "reconcile_first"}};
                out.failure_advice = ToolCallResult::FailureAdvice{
                    error["error_code"].get<std::string>(),
                    origin == Origin::arguments
                        ? "Supply only batch_id from an authorized memory review."
                    : reply.code == CommitCode::uncertain
                        ? "Ask the user to check /memory_review for this batch before any resubmission."
                        : "Ask the user to open /memory_review and verify that this batch is still authorized."};
                out.result.structured_json = error.dump();
                result.content = std::move(reply.text);
                out.receipt = InvocationReceipt{
                    rejected ? InvocationKind::rejected : InvocationKind::failed, *result.effect,
                    rejected ? execution::Retry::correct_input : execution::Retry::reconcile_first};
            }
            done(std::move(out));
        };
        auto invalid = [&](std::string reason) {
            finish({CommitCode::rejected, std::move(reason)}, Origin::arguments);
        };
        auto& args = request.arguments;
        if (!args.contains("batch_id"))
            return invalid("batch_id is required");
        if (!args.at("batch_id").is_string())
            return invalid("batch_id must be a string");
        if (args.size() != 1)
            return invalid("unexpected argument; accepted field: batch_id");
        auto batch = args.at("batch_id").get<std::string>();
        if (batch.empty() || batch.size() > 256 || batch.find('\0') != batch.npos)
            return invalid(
                "batch_id must contain 1..256 bytes and no NUL; use the exact review batch ID");
        if (start(std::move(batch), finish) != Enqueue::queued)
            finish({CommitCode::unavailable, "Memory review owner unavailable."});
    }};
    return tool;
}
}
