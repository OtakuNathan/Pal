#pragma once
#include "builtin_tool_reply.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "local_resident_text.hpp"
#include "tool_facet.hpp"
#include <pal_native/text_trim.hpp>

namespace pal::native_v1::bootstrap::channel_management {
using Access = lease::access::shared_access<LocalResidentTextChannel const>;
using A = ToolPluginAction;
using Json = ir::Json;
struct EndpointCall {
    Access owner;
    std::string call, name, kind;
    NativeToolDone done;
    std::string alias;
    void finish(Json payload, InvocationReceipt receipt, std::string prefix) const {
        if (!name.empty())
            wire_json::put(&payload, "endpoint_id", name);
        if (receipt.kind != InvocationKind::complete) {
            wire_json::put(&payload, "kind",
                           receipt.kind == InvocationKind::rejected ? "rejected" : "failed");
            wire_json::put(&payload, "retry",
                           receipt.retry == execution::Retry::correct_input ? "correct_input"
                                                                            : "reconcile_first");
        }
        auto document = payload.dump();
        std::optional<std::string> display;
        if (!prefix.empty())
            display.emplace(transfer::move(prefix) + document);
        done(BuiltinToolReply{"builtin:channel", call, alias}.structured(
            receipt, transfer::move(document), transfer::move(display)));
    }
    void reject(std::string code, std::string_view detail) const {
        finish({{"reason", detail.empty() ? std::string_view(code) : detail}, {"error_code", code}},
               {InvocationKind::rejected, ir::Effect::not_started, execution::Retry::correct_input},
               {});
    }
    void reject(std::string code) const {
        return reject(transfer::move(code), {});
    }

    void failure(std::string code, std::string reason, bool uncertain, int system) const {
        finish({{"error_code", code}, {"diagnostic", reason}, {"system", system}},
               {InvocationKind::failed, uncertain ? ir::Effect::unknown : ir::Effect::not_started,
                execution::Retry::reconcile_first},
               {});
    }
    void failure(std::string code, std::string reason, bool uncertain) const {
        return failure(transfer::move(code), transfer::move(reason), uncertain, 0);
    }
};
struct Operation : EndpointCall {
    A action;
    void success(ToolPluginReceipt result) const {
        finish({{"attached", result.attached},
                {"enabled", result.enabled},
                {"changed", result.changed},
                {"endpoint_type", kind}},
               {InvocationKind::complete, ir::Effect::applied}, {});
    }
    // Installed adapters read enabled and detached_at at open. Commit first
    // and compensate only if this call changed the durable preference.
    void activate() const {
        owner->save_endpoint(name, kind, action, [op = *this](PreferenceReceipt saved) {
            if (!saved.saved)
                return op.failure("channel_state_write_failed", "Activation was not started",
                                  saved.uncertain, saved.system);
            op.owner->change_endpoint(op.name, op.action, [op, saved](ToolPluginReceipt result) {
                if (result.ok)
                    return op.success(transfer::move(result));
                if (!saved.changed)
                    return op.failure("channel_transition_failed",
                                      std::exchange(result.diagnostic, {}), result.changed);
                auto undo = op.action == A::attach ? A::detach : A::disable;
                op.owner->save_endpoint(
                    op.name, op.kind, undo,
                    [op, result = transfer::move(result)](PreferenceReceipt rollback) {
                        if (!rollback.saved)
                            return op.failure("channel_rollback_failed",
                                              "Reconcile endpoint state before retrying", true,
                                              rollback.system);
                        op.failure("channel_transition_failed", result.diagnostic,
                                   result.changed || result.logical_unload_committed);
                    });
            });
        });
    }
    void changed(ToolPluginReceipt result) const {
        if (!result.ok)
            return failure("channel_transition_failed", std::exchange(result.diagnostic, {}),
                           result.changed || result.logical_unload_committed);
        if (action == A::reload || action == A::attach)
            return success(transfer::move(result));
        owner->save_endpoint(
            name, kind, action,
            [op = *this, result = transfer::move(result)](PreferenceReceipt receipt) {
                auto uncertain = receipt.uncertain;
                auto system = receipt.system;
                if (receipt.saved)
                    return op.success(result);
                if (!result.changed)
                    return op.failure("channel_state_write_failed", "Runtime unchanged", uncertain,
                                      system);
                auto undo = op.action == A::detach ? A::attach : A::enable;
                op.owner->change_endpoint(
                    op.name, undo, [op, uncertain, system](ToolPluginReceipt rollback) {
                        if (!rollback.ok)
                            return op.failure("channel_rollback_failed",
                                              std::exchange(rollback.diagnostic, {}), true, system);
                        op.failure("channel_state_write_failed", "Runtime preference restored",
                                   uncertain || op.action == A::detach || op.action == A::attach,
                                   system);
                    });
            });
    }
    void start(ToolCallRequest request) {
        auto* args = &request.arguments;
        if (!request.position.valid())
            return reject("invalid_route");
        if (!args->contains("name"))
            return reject("invalid_arguments", "name is required");
        if (!(*args)["name"].is_string())
            return reject("invalid_arguments", "name must be a string");
        if (!args->contains("operation"))
            return reject("invalid_arguments", "operation is required");
        if (!(*args)["operation"].is_string())
            return reject("invalid_arguments", "operation must be a string");
        if (args->size() != 2)
            return reject("invalid_arguments",
                          "unexpected argument; accepted fields: name, operation");
        auto endpoint = text::strip((*args)["name"].get<std::string>());
        if (endpoint.empty() || endpoint.find('\0') != endpoint.npos)
            return reject("invalid_arguments", "name must be nonblank and contain no NUL");
        auto verb = (*args)["operation"].get<std::string>();
        if (verb == "attach")
            action = A::attach;
        else if (verb == "detach")
            action = A::detach;
        else if (verb == "restart")
            action = A::reload;
        else if (verb == "enable")
            action = A::enable;
        else if (verb == "disable")
            action = A::disable;
        else
            return reject("invalid_arguments",
                          "operation must be attach, detach, restart, enable or disable");
        name.assign(transfer::move(endpoint));
        auto view = owner->channel_inventory();
        if (view.code != channel::HubCode::ok)
            return failure("channel_unavailable", "Channel observation failed", false);
        auto row = std::ranges::find(view.rows, name, &channel::EndpointObservation::id);
        if (row == view.rows.end())
            return reject("channel_not_found");
        kind.assign(row->kind);
        if (row->recovery) {
            if (row->attached && (action == A::attach || action == A::enable))
                return success({true, false, false, true, 0, {}});
            if (action == A::detach || action == A::disable)
                return reject("recovery_socket_control_channel");
            return reject("endpoint_operation_unsupported");
        }
        if (action == A::enable || (action == A::attach && !row->attached))
            return activate();
        owner->change_endpoint(name, action, [op = *this](ToolPluginReceipt result) {
            op.changed(transfer::move(result));
        });
    }
};
inline NativeToolSpec declaration(Access owner) {
    std::string alias = "manage_channel_endpoint";
    auto description =
        "Attach, detach, restart, enable or disable one channel endpoint through its lifecycle owner.";
    ir::Json schema{
        {"type", "object"},
        {"additionalProperties", false},
        {"required", Json::array({"name", "operation"})},
        {"properties",
         {{"name",
           {{"type", "string"},
            {"description",
             "Exact endpoint name returned by list_channel_endpoints. This is not a provider plugin name."},
            {"minLength", 1},
            {"pattern", R"(\S)"}}},
          {"operation",
           {{"type", "string"},
            {"description",
             "attach preserves an existing transport; restart replaces it. detach retains configuration. enable/disable persist acceptance state without replacing the runtime instance."},
            {"enum", Json::array({"attach", "detach", "restart", "enable", "disable"})}}}}}};
    auto prepare = NativeToolStart{[owner](ToolCallRequest request, NativeToolDone done) {
        Operation op{{owner,
                      std::exchange(request.call_id, {}),
                      {},
                      {},
                      transfer::move(done),
                      "manage_channel_endpoint"},
                     A::attach};
        op.start(transfer::move(request));
    }};
    NativeToolSpec tool{ToolSchedule::exclusive,
                        {alias, description, transfer::move(schema)},
                        "op_channel_mgmt_manage_endpoint",
                        "channel",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"manage", "channel", "endpoint"},
        .alias_action = {"manage"},
        .objects = {"endpoint", "endpoints"},
        .vocabulary = {"connect", "disconnect", "reconnect", "connection", "session", "transport",
                       "attach", "detach", "restart", "enable", "disable"},
        .purpose = {"attach", "detach", "restart", "enable", "disable", "channel", "endpoint",
                    "lifecycle", "owner"},
        .primary = {"manage"},
        .intents = {{{"reconnect", "channel", "endpoint", "transport"}, {"reconnect"}},
                    {{"restart", "disconnected", "endpoint", "connection"}, {"restart"}},
                    {{"重新", "连接", "掉线", "通道", "端点"}, {"连接"}}}};
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    for (std::size_t i = 0; i < rank.intents.size(); ++i)
        rank.intent_doc.insert(rank.intent_doc.end(), rank.intents[i].words.begin(),
                               rank.intents[i].words.end());
    tool.discovery.emplace(NativeDiscovery{
        "channel",
        "operation",
        "management",
        transfer::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "control"},
           {"idempotency", "non_idempotent"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when",
          "Choose attach to restore an explicitly detached endpoint or missing runtime instance; an already attached transport is preserved. Choose restart for an attached but broken or stuck connection: it replaces that endpoint's transport session. Choose detach to disconnect while retaining configuration. Choose enable or disable to persist message-acceptance state without rebuilding or removing the runtime instance. Every operation takes the same exact endpoint name from list_channel_endpoints."},
         {"do_not_use_when",
          "Provider implementation or provider-wide resources changed (use manage_plugin operation=reload). Sending messages or editing credentials. The recovery socket cannot be detached or disabled."}}});
    return tool;
}
}
