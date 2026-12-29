#pragma once
#include "builtin_tool_reply.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "memory_review_control.hpp"
#include "tool_facet.hpp"
namespace pal::native_v1::bootstrap::memory_commit {
using Json = ir::Json;
inline NativeToolSpec declaration(std::function<Enqueue(std::string, CommitDone)> start) {
    std::string alias = "commit_memory_candidates";
    auto description =
        "Commit a memory batch already authorized by the user's final review action.";
    ir::Json schema{
        {"type", "object"},
        {"additionalProperties", false},
        {"required", {"batch_id"}},
        {"properties",
         {{"batch_id",
           {{"type", "string"},
            {"description",
             "Exact batch_id returned by /memory_review or its review card; requires the user’s final batch-submit authorization."}}}}}};
    auto prepare = NativeToolStart{[start = transfer::move(start)](ToolCallRequest request,
                                                                   NativeToolDone done) {
        enum class Origin { arguments, review };
        auto finish = [call = std::exchange(request.call_id, {}),
                       done = transfer::move(done)](CommitReply reply, Origin origin) {
            BuiltinToolReply output{"builtin:memory", call, "commit_memory_candidates"};
            if (reply.code == CommitCode::complete) {
                auto display = "Memory review batch commit:\n" + reply.text;
                return done(output.structured({InvocationKind::complete, ir::Effect::applied},
                                              transfer::move(reply).text, transfer::move(display)));
            }
            bool rejected = reply.code == CommitCode::rejected;
            auto effect =
                reply.code == CommitCode::uncertain ? ir::Effect::unknown : ir::Effect::not_started;
            auto error =
                Json{{"error_code", origin == Origin::arguments           ? "invalid_arguments"
                                    : rejected                            ? "invalid"
                                    : reply.code == CommitCode::uncertain ? "settlement_unconfirmed"
                                                                          : "review_unavailable"},
                     {"kind", rejected ? "rejected" : "failed"},
                     {"effect", reply.code == CommitCode::uncertain ? "unknown" : "not_started"},
                     {"retry", rejected ? "correct_input" : "reconcile_first"}};
            auto advice = ToolCallResult::FailureAdvice{
                error["error_code"].get<std::string>(),
                origin == Origin::arguments
                    ? "Supply only batch_id from an authorized memory review."
                : reply.code == CommitCode::uncertain
                    ? "Ask the user to check /memory_review for this batch before any resubmission."
                    : "Ask the user to open /memory_review and verify that this batch is still authorized."};
            done(output.structured(
                {rejected ? InvocationKind::rejected : InvocationKind::failed, effect,
                 rejected ? execution::Retry::correct_input : execution::Retry::reconcile_first},
                error.dump(), transfer::move(reply).text, transfer::move(advice)));
        };
        auto invalid = [finish](std::string reason) {
            finish({CommitCode::rejected, transfer::move(reason)}, Origin::arguments);
        };
        auto* args = &request.arguments;
        if (!args->contains("batch_id"))
            return invalid("batch_id is required");
        if (!args->at("batch_id").is_string())
            return invalid("batch_id must be a string");
        if (args->size() != 1)
            return invalid("unexpected argument; accepted field: batch_id");
        auto batch = args->at("batch_id").get<std::string>();
        if (batch.empty() || batch.size() > 256 || batch.find('\0') != batch.npos)
            return invalid(
                "batch_id must contain 1..256 bytes and no NUL; use the exact review batch ID");
        if (start(transfer::move(batch), [finish](CommitReply reply) {
                finish(transfer::move(reply), Origin::review);
            }) != Enqueue::queued)
            finish({CommitCode::unavailable, "Memory review owner unavailable."}, Origin::review);
    }};
    NativeToolSpec tool{ToolSchedule::serial,
                        {alias, description, transfer::move(schema)},
                        "op_memory_commit_candidates",
                        "memory",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{.alias = alias,
                                          .lower_alias = alias,
                                          .domain = tool.domain,
                                          .alias_words = {"commit", "memory", "candidates"},
                                          .alias_action = {"commit"},
                                          .objects = {"candidate", "candidates"},
                                          .purpose = {"commit", "a", "memory", "batch", "already",
                                                      "authorized", "by", "the", "user", "s",
                                                      "final", "review", "action"},
                                          .primary = {"commit"}};
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    tool.discovery.emplace(NativeDiscovery{
        "memory",
        "operation",
        "",
        transfer::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "external_write"},
           {"idempotency", "non_idempotent"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when", "Retrying a previously authorized memory candidate batch."},
         {"do_not_use_when",
          "Candidates have not received the user's final batch approval. Use the review UI."}}});
    return tool;
}
}
