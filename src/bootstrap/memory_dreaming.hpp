#pragma once
#include "native_tool_execution.hpp"
#include <openssl/rand.h>
namespace pal::native_v1::bootstrap::memory_dreaming {
using Json = ir::Json;
inline constexpr std::array operations{"status", "start",     "resume", "report",
                                       "config", "configure", "enable", "disable"};
inline std::string_view invalid_argument(Json const& args) {
    if (!args.is_object())
        return "arguments must be an object";
    for (auto const& [key, value] : args.items()) {
        if (key == "operation") {
            if (!value.is_string() ||
                std::ranges::find(operations, value.get_ref<std::string const&>()) ==
                    operations.end())
                return "operation must be status, start, resume, report, config, configure, enable or disable";
        } else if (key == "dry_run") {
            if (!value.is_boolean())
                return "dry_run must be a boolean";
        } else if (key == "run_id") {
            if (!value.is_null() && !value.is_string())
                return "run_id must be a string or null";
        } else if (key == "config") {
            if (!value.is_null() && !value.is_object())
                return "config must be an object or null";
        } else
            return "unexpected argument; accepted fields: operation, dry_run, run_id, config";
    }
    if (args.value("operation", Json{}) == "configure" &&
        (!args.contains("config") || !args.at("config").is_object()))
        return "config is required and must be an object when operation=configure";
    return {};
}
inline NativeToolSpec declaration(std::string root, NativeToolExecutionHost::ReviewPort start,
                                  PluginControlDone terminal) {
    NativeToolSpec tool;
    tool.definition.name = "manage_memory_dreaming";
    tool.canonical = "op_memory_dreaming";
    tool.domain = "memory";
    tool.mode = execution::Mode::indirect;
    tool.definition.description = tool.summary =
        "Inspect, configure, enable automatic scheduling, start or resume memory duplicate consolidation.";
    auto& schema = tool.definition.input_schema;
    schema = {{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}};
    auto& props = schema["properties"];
    props["operation"] = {
        {"type", "string"},
        {"default", "status"},
        {"enum", operations},
        {"description",
         "status/report/resume use optional run_id; start uses optional dry_run; configure requires config. config/enable/disable use no other fields. Declared fields unused by the selected operation are ignored; undeclared fields are rejected."}};
    props["dry_run"] = {
        {"type", "boolean"},
        {"default", false},
        {"description", "Applies only to start; ignored for resume and other operations."}};
    props["run_id"] = {
        {"anyOf", Json::array({Json{{"type", "string"}}, Json{{"type", "null"}}})},
        {"default", nullptr},
        {"description",
         "Exact run_id returned by manage_memory_dreaming status/start or /dreaming status; omit to select the latest run."}};
    props["config"] = {
        {"anyOf", Json::array({Json{{"type", "object"}, {"additionalProperties", true}},
                               Json{{"type", "null"}}})},
        {"default", nullptr},
        {"description",
         "Partial configuration object for configure; inspect config first for supported fields. enabled controls automatic scheduling, not manual runs. Changes affect the next run."}};
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"manage", "memory", "dreaming"};
    rank.alias_action = rank.primary = {"manage"};
    rank.objects = {"consolidation", "duplicate", "duplicates"};
    rank.vocabulary = {"deduplicate", "dedup",  "merge",     "status", "start",  "resume",
                       "report",      "config", "configure", "enable", "disable"};
    rank.domain_base =
        rank.purpose = {"inspect", "configure", "enable", "automatic", "scheduling",   "start",
                        "or",      "resume",    "memory", "duplicate", "consolidation"};
    tool.discovery = NativeDiscovery{
        "memory",
        "operation",
        "",
        std::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "local_write"},
           {"idempotency", "idempotent"},
           {"lifecycle_access", "shared"},
           {"paging", "supported"},
           {"retry_policy", "automatic"}}},
         {"use_when",
          "The user requests dreaming, a dry run, its status/report, or changes to automatic scheduling and configuration."},
         {"do_not_use_when", "For immediate memory corrections, use update_memory."}}};
    tool.handler = NativeToolStart{[root = std::move(root), start = std::move(start),
                                    terminal = std::move(terminal)](ToolCallRequest request,
                                                                    NativeToolDone done) {
        auto finish = [call = std::move(request.call_id), done = std::move(done)](
                          std::string text, InvocationReceipt receipt, bool missing = false) {
            ToolCallResult out;
            out.provider_id = "builtin:memory";
            auto& result = out.result.value;
            result.call_id = call;
            result.name = "manage_memory_dreaming";
            result.ok = receipt.kind == InvocationKind::complete;
            result.status = result.ok ? "ok" : "error";
            result.effect = receipt.effect;
            if (result.ok) {
                out.result.structured_json = text;
                result.content = "Dreaming:\n" + text;
            } else {
                Json error{
                    {"error_code", missing ? "run_not_found"
                                   : receipt.kind == InvocationKind::rejected
                                       ? "invalid_arguments"
                                       : "dreaming_unavailable"},
                    {"retry", receipt.retry == execution::Retry::correct_input ? "correct_input"
                                                                               : "reconcile_first"},
                    {"effect", receipt.effect == ir::Effect::unknown ? "unknown" : "not_started"}};
                out.result.structured_json = error.dump();
                out.failure_advice = ToolCallResult::FailureAdvice{
                    error["error_code"].get<std::string>(),
                    missing
                        ? "Use manage_memory_dreaming(operation=\"status\") to find an existing run_id before requesting resume."
                    : receipt.kind == InvocationKind::rejected
                        ? "Correct the reported Dreaming arguments before resubmitting."
                    : receipt.effect == ir::Effect::unknown
                        ? "Check manage_memory_dreaming(operation=\"status\") and the run report before repeating the operation."
                        : "Check that Dreaming is available in this runtime before trying again."};
                result.content = std::move(text);
            }
            out.receipt = receipt;
            done(std::move(out));
        };
        auto args = std::move(request.arguments);
        if (auto detail = invalid_argument(args); !detail.empty())
            return finish("manage_memory_dreaming: " + std::string(detail),
                          {InvocationKind::rejected, ir::Effect::not_started,
                           execution::Retry::correct_input});
        auto op = args.value("operation", std::string("status"));
        bool read = op == "config" || op == "report" || op == "status";
        bool preview = op == "start" && args.value("dry_run", false);
        std::string path;
        if (preview) {
            std::array<unsigned char, 16> bytes{};
            if (RAND_bytes(bytes.data(), bytes.size()) != 1)
                return finish("Preview identity unavailable.",
                              {InvocationKind::failed, ir::Effect::not_started,
                               execution::Retry::reconcile_first});
            std::string id;
            constexpr char digits[] = "0123456789abcdef";
            for (auto b : bytes) {
                id += digits[b >> 4];
                id += digits[b & 15];
            }
            path = root + "/memory/dry_runs/" + id;
            args["preview_id"] = std::move(id);
        }
        auto code = start(
            "dreaming", std::move(args),
            [finish, read, manual = op == "start" || op == "resume", resume = op == "resume",
             path = std::move(path)](PluginControlReply reply) {
                if (reply.ok && !path.empty())
                    return finish(Json{{"status", "started"}, {"dry_run_root", path}}.dump(),
                                  {InvocationKind::complete, ir::Effect::applied});
                auto record = Json::parse(reply.text, nullptr, false);
                if (reply.ok && record.is_object()) {
                    if (resume && record.contains("status") && record["status"] == "not_found")
                        return finish(
                            "Cannot resume Dreaming. The requested run_id does not exist.",
                            {InvocationKind::rejected, ir::Effect::not_started,
                             execution::Retry::correct_input},
                            true);
                    // A reservation returns an existing run without starting a new attempt.
                    bool observed = manual && record.contains("status") &&
                                    (record["status"] == "running" ||
                                     (resume && record["status"] == "completed"));
                    return finish(record.dump(),
                                  {InvocationKind::complete,
                                   read || observed ? ir::Effect::none : ir::Effect::applied});
                }
                if (reply.ok && reply.text.starts_with("Invalid dreaming configuration:"))
                    return finish(std::move(reply.text),
                                  {InvocationKind::rejected, ir::Effect::not_started,
                                   execution::Retry::correct_input});
                finish("Dreaming operation failed.",
                       {InvocationKind::failed,
                        read ? ir::Effect::not_started : ir::Effect::unknown,
                        execution::Retry::reconcile_first});
            },
            preview ? terminal : PluginControlDone{});
        if (code != Enqueue::queued)
            finish(code == Enqueue::closed ? "Dreaming is only available on the main Pal runtime."
                                           : "Dreaming service busy.",
                   {InvocationKind::failed, ir::Effect::not_started,
                    execution::Retry::reconcile_first});
    }};
    return tool;
}
}
