#pragma once
#include "../include/pal_native/static_flow.hpp"
#include "builtin_tool_reply.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "plugin_observation.hpp"
#include "plugin_inventory_work.hpp"
#include "native_tool_execution.hpp"
#include "../config/plugin_batch.hpp"

namespace pal::native_v1::bootstrap::plugin_rescan {
namespace p = config::plugins;
namespace batch = config::plugin_batch;
using Json = ir::Json;
inline NativeToolSpec declaration(NativeToolStart handler) {
    std::string alias = "rescan_plugins";
    auto description =
        "Rescan plugin metadata, optionally attaching only newly discovered enabled first-party plugins.";
    ir::Json schema{{"type", "object"},
                    {"additionalProperties", false},
                    {"properties",
                     {{"mode",
                       {{"type", "string"},
                        {"enum", Json::array({"scan", "scan_and_attach_new_first_party"})},
                        {"default", "scan"}}}}}};
    auto prepare = transfer::move(handler);
    NativeToolSpec tool{ToolSchedule::exclusive,
                        {alias, description, transfer::move(schema)},
                        "op_plugin_mgmt_rescan",
                        "plugin",
                        description,
                        {},
                        execution::Mode::indirect,
                        transfer::move(prepare)};
    tool.requires_plugin_management = true;
    auto rank = execution::search::Record{
        .alias = alias,
        .lower_alias = alias,
        .domain = tool.domain,
        .alias_words = {"rescan", "plugins"},
        .alias_action = {"rescan"},
        .objects = {"plugin", "plugins"},
        .vocabulary = {"plugin", "plugins", "discover", "scan", "attach", "new", "first", "party"},
        .purpose = {"rescan", "plugin", "metadata", "optionally", "attaching", "only", "newly",
                    "discovered", "enabled", "first", "party", "plugins"},
        .primary = {"rescan"}};
    rank.domain_base.assign(rank.purpose.begin(), rank.purpose.end());
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    tool.discovery.emplace(NativeDiscovery{
        "plugins",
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
          "After installation or manifest changes. Default mode=scan discovers metadata only. Explicit mode=scan_and_attach_new_first_party also attaches newly discovered enabled first-party plugins. Inspect scan_errors and attach_errors separately; neither mode reloads existing code or enables disabled plugins."},
         {"do_not_use_when",
          "Reloading or restarting one specific plugin (use manage_plugin operation=reload)."}}});
    return tool;
}
inline ToolCallResult result(std::string call, Json body, InvocationKind kind, ir::Effect effect) {
    InvocationReceipt receipt{kind, effect};
    if (kind != InvocationKind::complete)
        receipt.retry.emplace(kind == InvocationKind::rejected ? execution::Retry::correct_input
                                                               : execution::Retry::reconcile_first);
    return BuiltinToolReply{"builtin:plugins", transfer::move(call), "rescan_plugins"}.structured(
        receipt, body.dump());
}
struct Request {
    std::string call;
    bool attach;
    NativeToolDone done;
};
inline std::optional<Request> validate(ToolCallRequest req, NativeToolDone done) {
    auto* args = &req.arguments;
    bool valid_position = req.position.valid();
    auto diagnostic = [args, valid_position]() -> std::string_view {
        if (!valid_position)
            return "Invalid resident call position.";
        else if (!args->is_object())
            return "arguments must be an object";
        else if (!args->empty() && (args->size() != 1 || !args->contains("mode")))
            return "unexpected argument; accepted field: mode";
        else if (args->contains("mode") && (*args)["mode"] != "scan" &&
                 (*args)["mode"] != "scan_and_attach_new_first_party")
            return "mode must be scan or scan_and_attach_new_first_party";
        return {};
    }();
    if (!diagnostic.empty()) {
        Json body{{"ok", false},
                  {"error",
                   {{"code", valid_position ? "invalid_arguments" : "invalid_route"},
                    {"message", diagnostic}}}};
        done(result(transfer::move(req).call_id, transfer::move(body), InvocationKind::rejected,
                    ir::Effect::not_started));
        return {};
    }
    bool attach = !args->empty() && (*args)["mode"] != "scan";
    return Request{transfer::move(req).call_id, attach, transfer::move(done)};
}
// Only the resident publishes this catalogue. Cold composition and live
// membership retain their own independent identities.
struct Catalogue {
    std::optional<p::Roster> published;
    std::string status = "startup";
    Json errors = Json::array();
    Json reject(Json reason) {
        status.assign("error");
        errors.clear();
        errors.push_back(transfer::move(reason));
        return errors;
    }
    void commit(p::Roster roster) {
        published.emplace(transfer::move(roster));
        status.assign("ok");
        errors.clear();
    }
};
struct Attempt {
    Request request;
    Json body = {{"first_party_discovered", 0},
                 {"third_party_discovered", 0},
                 {"scan_errors", Json::array()}};
    batch::Owner order;
    std::set<std::string> eligible;
    void begin_scan() {
        if (!request.attach)
            return;
        wire_json::put(&body, "new_first_party_plugins", Json::array());
        wire_json::put(&body, "attached_new_first_party_plugins", Json::array());
        wire_json::put(&body, "attach_errors", Json::object());
    }
    void scan_counts(std::size_t first, std::size_t third) {
        wire_json::put(&body, "first_party_discovered", first);
        wire_json::put(&body, "third_party_discovered", third);
    }
    void reject(Json errors) {
        wire_json::put(&body, "scan_errors", transfer::move(errors));
    }
    void attachment_failure(std::string target, std::string diagnostic) {
        wire_json::put(&body["attach_errors"], transfer::move(target),
                       diagnostic.empty() ? "Plugin attachment failed"
                                          : transfer::move(diagnostic));
    }
    void finish(bool committed) {
        bool ok = body["scan_errors"].empty() &&
                  (!body.contains("attach_errors") || body["attach_errors"].empty());
        request.done(result(std::exchange(request.call, {}), std::exchange(body, {}),
                            ok ? InvocationKind::complete : InvocationKind::failed,
                            committed ? ir::Effect::applied : ir::Effect::none));
    }
    batch::Step settled(batch::Step step, bool ok, std::string diagnostic) {
        if (ok)
            body["attached_new_first_party_plugins"].push_back(step.target);
        else
            attachment_failure(step.target, transfer::move(diagnostic));
        return order.settle({step.ticket, step.sequence, step.action, transfer::move(step).target,
                             config::plugin_attach::CallbackReceipt{
                                 ok ? batch::Status::ok : batch::Status::error, {}}});
    }
};
using Next = std::function<void(batch::Step, ToolPluginReceipt)>;
inline bool advance(lease::access::exclusive_access<Attempt> tx, batch::Step initial,
                    NativeToolExecutionHost::AttachPlugin attach, Next next) {
    auto pending = ff_static::pending(transfer::move(initial));
    for (;;) {
        auto step = pending.steal();
        if (step.code != batch::Code::ok)
            break;
        if (step.action == batch::Action::done)
            return true;
        if (step.action == batch::Action::probe_enabled) {
            bool eligible = tx->eligible.contains(step.target);
            pending.emplace(tx->order.settle({step.ticket, step.sequence, step.action,
                                              transfer::move(step).target, batch::Fact{eligible}}));
            continue;
        }
        if (step.action != batch::Action::attach)
            break;
        auto code = attach ? attach(step.target,
                                    [next, step](ToolPluginReceipt reply) {
                                        next(step, transfer::move(reply));
                                    })
                           : Enqueue::closed;
        if (code == Enqueue::queued)
            return false;
        pending.emplace(tx->settled(transfer::move(step), false,
                                    code == Enqueue::invalid
                                        ? "No installed binding for this plugin"
                                        : "Plugin attachment unavailable"));
    }
    tx->attachment_failure("_batch", "Plugin attachment batch failed");
    return true;
}
inline std::optional<batch::Step> reject(lease::access::exclusive_access<Catalogue> catalogue,
                                         lease::access::exclusive_access<Attempt> tx, Json error) {
    auto details = catalogue->reject(transfer::move(error));
    tx->reject(transfer::move(details));
    return {};
}
inline std::optional<batch::Step> publish(lease::access::exclusive_access<Catalogue> catalogue,
                                          lease::access::exclusive_access<Attempt> tx,
                                          plugin_observation::Snapshot prior,
                                          InstalledRegistryObservation observation,
                                          NativeToolExecutionHost::DiscoverPlugins discover) {
    tx->begin_scan();
    if (auto* fault = std::get_if<InstalledLanguageFailure>(&observation))
        return reject(transfer::move(catalogue), transfer::move(tx),
                      {{"code", "plugin_scan_failed"},
                       {"stage", static_cast<int>(fault->stage)},
                       {"detail", fault->detail},
                       {"system", fault->system}});
    auto roster = std::get<p::Roster>(transfer::move(observation));
    std::map<std::string, p::Source> previous;
    for (auto row = prior.roster.rows.begin(); row != prior.roster.rows.end(); ++row)
        previous.emplace(row->manifest.id, row->manifest.source);
    batch::Begin plan{1, batch::Mode::startup, {}, false, {}};
    std::vector<NativeToolExecutionHost::Discovery> candidates;
    std::size_t first = 0;
    for (auto row = roster.rows.begin(); row != roster.rows.end(); ++row) {
        auto* m = &row->manifest;
        if (auto found = previous.find(m->id);
            found != previous.end() && found->second != m->source)
            return reject(transfer::move(catalogue), transfer::move(tx),
                          {{"code", "plugin_source_changed"}, {"plugin", m->id}});
        if (m->source == p::Source::first_party)
            ++first;
        if (m->source == p::Source::first_party && !previous.contains(m->id) &&
            !prior.live.contains(m->id) && m->id == m->module && !m->native_memory &&
            m->channel_types.empty() && !row->removal_pending && m->id != "dreaming" &&
            m->id != "bunshin" &&
            (m->requires_ports.empty() ||
             m->requires_ports == std::vector<std::string>{"core:control"}) &&
            m->id.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == m->id.npos)
            candidates.push_back({m->id,
                                  row->enabled,
                                  m->enabled_default,
                                  {m->version, m->requires_plugins, !m->requires_ports.empty()}});
        if (!tx->request.attach)
            continue;
        if (!row->removal_pending)
            plan.nodes.push_back({m->id, m->requires_plugins, m->requires_ports});
        if (m->source != p::Source::first_party || previous.contains(m->id))
            continue;
        tx->body["new_first_party_plugins"].push_back(m->id);
        if (row->enabled && !row->removal_pending && !prior.live.contains(m->id))
            tx->eligible.insert(m->id);
    }
    tx->scan_counts(first, roster.rows.size() - first);
    // A missing file cannot evict the declaration of a still-owned generation.
    for (auto old : transfer::Drain{std::exchange(prior.roster.rows, {})}) {
        if (prior.live.contains(old.manifest.id) &&
            std::ranges::find(roster.rows, old.manifest.id, &p::RosterRow::identity) ==
                roster.rows.end())
            roster.rows.push_back(transfer::move(old));
    }
    if (!candidates.empty() && (!discover || !discover(transfer::move(candidates))))
        return reject(transfer::move(catalogue), transfer::move(tx),
                      {{"code", "plugin_registration_unavailable"}});
    catalogue->commit(transfer::move(roster));
    if (!tx->request.attach)
        return batch::Step{};
    return tx->order.begin(transfer::move(plan));
}
}
