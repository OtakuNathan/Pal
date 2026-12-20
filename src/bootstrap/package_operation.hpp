#pragma once
#include "tool_facet.hpp"
#include "package_runtime.hpp"

namespace pal::native_v1::bootstrap::package_operation {
namespace pkg = config::packages;
using Json = ir::Json;
enum class Action { prepare, install, uninstall };
struct Request {
    pkg::job::Operation operation;
    unsigned wait;
};
inline std::variant<Request, std::string_view> parse(Action action, Json args) {
    if (!args.is_object())
        return "arguments must be an object";
    unsigned wait = 1000;
    if (auto w = args.find("wait_ms"); w != args.end()) {
        if (!w->is_number_integer() || *w < 0 || *w > 5000)
            return "wait_ms must be an integer from 0 to 5000";
        wait = w->get<unsigned>();
    }
    if (action == Action::install) {
        if (!args.contains("path"))
            return "path is required";
        if (!args["path"].is_string())
            return "path must be a string";
        if (args.size() != (args.contains("wait_ms") ? 2u : 1u))
            return "unexpected argument; accepted fields: path, wait_ms";
        auto path = args["path"].get<std::string>();
        if (path.empty() || path.find('\0') != path.npos || !ir::valid_utf8(path))
            return "path must be nonempty UTF-8 text without NUL";
        return Request{pkg::job::Install{std::move(path)}, wait};
    }
    if (!args.contains("name"))
        return "name is required";
    if (!args["name"].is_string())
        return "name must be a string";
    for (auto const& [key, value] : args.items())
        if (key != "name" && key != "wait_ms" &&
            key != (action == Action::uninstall ? "purge_data" : "kind"))
            return action == Action::uninstall
                       ? "unexpected argument; accepted fields: name, purge_data, wait_ms"
                       : "unexpected argument; accepted fields: name, kind, wait_ms";
    auto name = args["name"].get<std::string>();
    if (!pkg::package_id(name))
        return "name must be an exact package ID; use list_plugins or list_channel_endpoints to identify the target";
    if (action == Action::uninstall) {
        if (args.contains("purge_data") && !args["purge_data"].is_boolean())
            return "purge_data must be a boolean";
        return Request{pkg::job::Uninstall{std::move(name), args.value("purge_data", false)}, wait};
    }
    auto kind = pkg::Kind::plugin;
    if (auto k = args.find("kind"); k != args.end()) {
        if (*k == "builtin")
            kind = pkg::Kind::builtin;
        else if (*k == "provider")
            kind = pkg::Kind::provider;
        else if (*k != "plugin")
            return "kind must be plugin, provider or builtin";
    }
    return Request{pkg::job::Prepare{std::move(name), kind}, wait};
}
struct Reply {
    std::string call, alias;
    NativeToolDone done;
    void send(Json payload, InvocationReceipt receipt) const {
        ToolCallResult out;
        out.provider_id = "builtin:plugins";
        auto& value = out.result.value;
        value.call_id = call;
        value.name = alias;
        value.ok = receipt.kind == InvocationKind::complete;
        value.status = value.ok ? "ok" : "error";
        value.effect = receipt.effect;
        if (!value.ok) {
            auto code = payload.contains("error_code") && payload["error_code"].is_string()
                            ? payload["error_code"].get<std::string>()
                            : "package_operation_failed";
            bool submitted = payload.contains("job_id") && payload["job_id"].is_string();
            if (receipt.retry != execution::Retry::correct_input)
                out.failure_advice = ToolCallResult::FailureAdvice{
                    code,
                    submitted
                        ? "Inspect this job with inspect_package_status(job_id=...) before addressing the reported failure. Do not submit another job yet."
                    : receipt.effect == ir::Effect::not_started
                        ? "No new job started. Check inspect_package_status for active jobs before trying again."
                        : "Submission or effects are unconfirmed. Use inspect_package_status to check recent jobs before resubmitting."};
            payload["retry"] = receipt.retry == execution::Retry::correct_input ? "correct_input"
                                                                                : "reconcile_first";
            payload["effect"] =
                receipt.effect == ir::Effect::not_started ? "not_started" : "unknown";
        }
        value.content = payload.dump();
        out.result.structured_json = value.content;
        out.receipt = receipt;
        done(std::move(out));
    }
    void complete(pkg::Outcome result) const {
        if (auto* record = std::get_if<Json>(&result))
            result = pkg::project_record(std::move(*record));
        if (auto* error = std::get_if<pkg::Failure>(&result))
            return send(
                {{"error_code", "package_operation_failed"},
                 {"error", error->diagnostic},
                 {"system", error->system}},
                {InvocationKind::failed, ir::Effect::unknown, execution::Retry::reconcile_first});
        auto payload = std::get<Json>(std::move(result));
        if (!payload.is_object() || !payload.contains("status") ||
            (payload["status"] != "ready" && payload["status"] != "running" &&
             payload["status"] != "failed"))
            return send(
                {{"error_code", "package_operation_failed"},
                 {"error", "Invalid package job receipt"}},
                {InvocationKind::failed, ir::Effect::unknown, execution::Retry::reconcile_first});
        if (payload["status"] == "failed") {
            // The job reached a terminal failure. Installation effects may be partial.
            if (!payload.contains("error_code") || !payload["error_code"].is_string() ||
                payload["error_code"].empty())
                payload["error_code"] = "package_job_failed";
            return send(std::move(payload), {InvocationKind::failed, ir::Effect::unknown,
                                             execution::Retry::reconcile_first});
        }
        // A durable job handle confirms submission, not successful preparation.
        send(std::move(payload), {InvocationKind::complete, ir::Effect::applied});
    }
};
using Start = std::function<Enqueue(std::string, Request, package_runtime::Done)>;
inline NativeToolSpec declaration(Action action, Start start) {
    bool install = action == Action::install, remove = action == Action::uninstall;
    NativeToolSpec tool;
    tool.definition.name = remove    ? "uninstall_plugin"
                           : install ? "install_package"
                                     : "prepare_package";
    tool.canonical = remove    ? "op_plugin_mgmt_uninstall"
                     : install ? "op_plugin_package_install"
                               : "op_plugin_package_prepare";
    tool.domain = "plugin";
    tool.mode = execution::Mode::indirect;
    tool.requires_plugin_management = true;
    if (install) {
        tool.definition.description = tool.summary =
            "Install a local plugin or channel provider package, prepare its private dependencies, and activate it through its owner.";
        tool.definition.input_schema = {
            {"type", "object"},
            {"additionalProperties", false},
            {"required", Json::array({"path"})},
            {"properties",
             {{"path",
               {{"type", "string"},
                {"description", "Local .palpkg or legacy provider .whl path."}}},
              {"wait_ms",
               {{"type", "integer"},
                {"minimum", 0},
                {"maximum", 5000},
                {"default", 1000},
                {"description",
                 "Wait briefly for completion; a longer job returns its id and reports whether a completion event is scheduled to wake Pal for the initiating task. Does not set the job's deadline."}}}}}};
    } else {
        tool.definition.description = tool.summary =
            "Prepare or repair an installed package's dependencies without modifying Pal's Python environment.";
        tool.definition.input_schema = {
            {"type", "object"},
            {"additionalProperties", false},
            {"required", Json::array({"name"})},
            {"properties",
             {{"name",
               {{"type", "string"},
                {"description",
                 "Installed plugin, channel provider, or builtin plugin id; select the matching kind."}}},
              {"kind",
               {{"type", "string"},
                {"enum", Json::array({"plugin", "provider", "builtin"})},
                {"default", "plugin"}}},
              {"wait_ms",
               {{"type", "integer"},
                {"minimum", 0},
                {"maximum", 5000},
                {"default", 1000},
                {"description",
                 "Bounded completion wait, not a job deadline. Longer jobs return a handle and notification availability."}}}}}};
    }
    if (remove) {
        tool.definition.description = tool.summary =
            "Uninstall a third-party plugin through detach and remove its installation registration; retain data by default.";
        auto& properties = tool.definition.input_schema["properties"];
        properties["name"]["description"] =
            "Exact installed third-party plugin id from list_plugins.";
        properties.erase("kind");
        properties["purge_data"] = {
            {"type", "boolean"},
            {"default", false},
            {"description",
             "Also delete declared plugin-owned data and retained configuration. Requires [uninstall] data_paths in the plugin manifest; absent declarations reject purge before detach."}};
    }
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    if (remove) {
        rank.alias_words = {"uninstall", "plugin"};
        rank.alias_action = rank.primary = {"uninstall"};
        rank.objects = rank.vocabulary = {"plugin", "plugins"};
        rank.purpose = {"uninstall",    "third",  "party",  "plugin",
                        "through",      "detach", "remove", "installation",
                        "registration", "retain", "data",   "default"};
    } else if (install) {
        rank.alias_words = {"install", "package"};
        rank.alias_action = rank.primary = {"install"};
        rank.objects =
            rank.vocabulary = {"package", "packages", "plugin", "plugins", "provider", "providers"};
        rank.purpose = {"install", "local",   "plugin",       "channel",  "provider", "package",
                        "prepare", "private", "dependencies", "activate", "through",  "owner"};
    } else {
        rank.alias_words = {"prepare", "package"};
        rank.alias_action = rank.primary = {"prepare"};
        rank.objects = {"package", "packages", "dependency", "dependencies"};
        rank.vocabulary = {"package", "packages", "dependency", "dependencies", "repair"};
        rank.purpose = {"prepare", "repair",    "installed", "package", "dependencies",
                        "without", "modifying", "pal",       "python",  "environment"};
    }
    rank.domain_base = rank.purpose;
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    tool.discovery = NativeDiscovery{
        "plugins",
        "operation",
        remove ? "management" : "package",
        std::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "local_write"},
           {"idempotency", "non_idempotent"},
           {"lifecycle_access", "owner_managed"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when",
          remove
              ? "The user wants to remove an installed community plugin, optionally clearing declared owned data."
          : install
              ? "A plugin or channel provider .palpkg, or legacy provider .whl, is ready to install or upgrade. The call briefly waits for completion; longer jobs report notification availability. A scheduled completion event wakes Pal to continue the initiating task; do not poll."
              : "An installed plugin, channel provider, or builtin such as web_fetch has missing runtime dependencies; select its package kind. Briefly waits for completion; if a completion notice is scheduled, do not poll."},
         {"do_not_use_when",
          remove
              ? "Temporary detach or disabling startup. Built-in plugins and channel providers cannot be uninstalled here."
          : install ? "Only dependencies of an installed package need repair; use prepare_package."
                    : "Installing a new artifact; use install_package."}}};
    tool.handler = NativeToolStart{[action, alias = tool.definition.name, start = std::move(start)](
                                       ToolCallRequest req, NativeToolDone done) {
        Reply reply{std::move(req.call_id), alias, std::move(done)};
        auto parsed = parse(action, std::move(req.arguments));
        if (auto detail = std::get_if<std::string_view>(&parsed))
            return reply.send({{"error_code", "invalid_arguments"}, {"error", *detail}},
                              {InvocationKind::rejected, ir::Effect::not_started,
                               execution::Retry::correct_input});
        auto code = start(std::move(req.turn_id), std::get<Request>(std::move(parsed)),
                          [reply](pkg::Outcome result) { reply.complete(std::move(result)); });
        if (code != Enqueue::queued)
            reply.send(
                {{"error_code", "package_operation_failed"},
                 {"error",
                  code == Enqueue::full
                      ? "A package operation is already running; use inspect_package_status before retrying"
                  : action == Action::uninstall ? "Plugin removal unavailable"
                  : action == Action::install   ? "Package installation unavailable"
                                                : "Package preparation unavailable"}},
                {InvocationKind::rejected, ir::Effect::not_started,
                 execution::Retry::reconcile_first});
    }};
    return tool;
}
}
