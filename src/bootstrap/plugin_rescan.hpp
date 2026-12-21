#pragma once
#include "plugin_observation.hpp"
#include "plugin_inventory_work.hpp"
#include "native_tool_execution.hpp"
#include "../config/plugin_batch.hpp"

namespace pal::native_v1::bootstrap::plugin_rescan {
namespace p = config::plugins;
namespace batch = config::plugin_batch;
using Json = ir::Json;
inline NativeToolSpec declaration(NativeToolStart handler) {
    NativeToolSpec tool;
    tool.definition.name = "rescan_plugins";
    tool.canonical = "op_plugin_mgmt_rescan";
    tool.domain = "plugin";
    tool.mode = execution::Mode::indirect;
    tool.requires_plugin_management = true;
    tool.definition.description = tool.summary =
        "Rescan plugin metadata, optionally attaching only newly discovered enabled first-party plugins.";
    tool.definition.input_schema = {
        {"type", "object"},
        {"additionalProperties", false},
        {"properties",
         {{"mode",
           {{"type", "string"},
            {"enum", Json::array({"scan", "scan_and_attach_new_first_party"})},
            {"default", "scan"}}}}}};
    execution::search::Record rank;
    rank.alias = rank.lower_alias = tool.definition.name;
    rank.domain = tool.domain;
    rank.alias_words = {"rescan", "plugins"};
    rank.alias_action = rank.primary = {"rescan"};
    rank.objects = {"plugin", "plugins"};
    rank.vocabulary = {"plugin", "plugins", "discover", "scan", "attach", "new", "first", "party"};
    rank.purpose = {"rescan", "plugin",     "metadata", "optionally", "attaching", "only",
                    "newly",  "discovered", "enabled",  "first",      "party",     "plugins"};
    rank.domain_base = rank.purpose;
    rank.domain_base.insert(rank.domain_base.end(), rank.vocabulary.begin(), rank.vocabulary.end());
    tool.discovery = NativeDiscovery{
        "plugins",
        "operation",
        "management",
        std::move(rank),
        {{"tags", Json::array()},
         {"execution",
          {{"effect_kind", "control"},
           {"idempotency", "non_idempotent"},
           {"lifecycle_access", "exclusive"},
           {"paging", "supported"},
           {"retry_policy", "reconcile_first"}}},
         {"use_when",
          "After installation or manifest changes. Default mode=scan discovers metadata only. Explicit mode=scan_and_attach_new_first_party also attaches newly discovered enabled first-party plugins. Inspect scan_errors and attach_errors separately; neither mode reloads existing code or enables disabled plugins."},
         {"do_not_use_when",
          "Reloading or restarting one specific plugin (use manage_plugin operation=reload)."}}};
    tool.handler = std::move(handler);
    return tool;
}
inline ToolCallResult result(std::string call, Json body, InvocationKind kind, ir::Effect effect) {
    ToolCallResult out;
    out.provider_id = "builtin:plugins";
    auto& value = out.result.value;
    value.call_id = std::move(call);
    value.name = "rescan_plugins";
    value.ok = kind == InvocationKind::complete;
    value.status = value.ok ? "ok" : "error";
    value.effect = effect;
    value.content = body.dump();
    out.result.structured_json = value.content;
    out.receipt = InvocationReceipt{kind, effect};
    if (!value.ok)
        out.receipt->retry = kind == InvocationKind::rejected ? execution::Retry::correct_input
                                                              : execution::Retry::reconcile_first;
    return out;
}
struct Request {
    std::string call;
    bool attach;
    NativeToolDone done;
};
inline std::optional<Request> validate(ToolCallRequest req, NativeToolDone done) {
    auto& args = req.arguments;
    bool exclusive = req.position.valid() && req.position.count == 1;
    std::string_view diagnostic;
    if (!exclusive)
        diagnostic = "Plugin rescan requires an exclusive call.";
    else if (!args.is_object())
        diagnostic = "arguments must be an object";
    else if (!args.empty() && (args.size() != 1 || !args.contains("mode")))
        diagnostic = "unexpected argument; accepted field: mode";
    else if (args.contains("mode") && args["mode"] != "scan" &&
             args["mode"] != "scan_and_attach_new_first_party")
        diagnostic = "mode must be scan or scan_and_attach_new_first_party";
    if (!diagnostic.empty()) {
        done(result(std::move(req.call_id),
                    {{"ok", false},
                     {"error",
                      {{"code", exclusive ? "invalid_arguments" : "invalid_route"},
                       {"message", diagnostic}}}},
                    InvocationKind::rejected, ir::Effect::not_started));
        return {};
    }
    return Request{std::move(req.call_id), !args.empty() && args["mode"] != "scan",
                   std::move(done)};
}
// Only the resident publishes this catalogue. Cold composition and live
// membership retain their own independent identities.
struct Catalogue {
    std::optional<p::Roster> published;
    std::string status = "startup";
    Json errors = Json::array();
};
struct Attempt {
    Request request;
    Json body = {{"first_party_discovered", 0},
                 {"third_party_discovered", 0},
                 {"scan_errors", Json::array()}};
    batch::Owner order;
    std::set<std::string> eligible;
    void finish(bool committed) {
        bool ok = body["scan_errors"].empty() &&
                  (!body.contains("attach_errors") || body["attach_errors"].empty());
        request.done(result(std::move(request.call), std::move(body),
                            ok ? InvocationKind::complete : InvocationKind::failed,
                            committed ? ir::Effect::applied : ir::Effect::none));
    }
    batch::Step settled(batch::Step step, bool ok, std::string diagnostic) {
        if (ok)
            body["attached_new_first_party_plugins"].push_back(step.target);
        else
            body["attach_errors"][step.target] =
                diagnostic.empty() ? "Plugin attachment failed" : std::move(diagnostic);
        return order.settle({step.ticket, step.sequence, step.action, std::move(step.target),
                             config::plugin_attach::CallbackReceipt{
                                 ok ? batch::Status::ok : batch::Status::error, {}}});
    }
};
using Next = std::function<void(batch::Step, ToolPluginReceipt)>;
inline bool advance(lease::access::exclusive_access<Attempt> tx, batch::Step step,
                    NativeToolExecutionHost::AttachPlugin attach, Next next) {
    while (step.code == batch::Code::ok) {
        if (step.action == batch::Action::done)
            return true;
        if (step.action == batch::Action::probe_enabled) {
            bool eligible = tx->eligible.contains(step.target);
            step = tx->order.settle({step.ticket, step.sequence, step.action,
                                     std::move(step.target), batch::Fact{eligible}});
            continue;
        }
        if (step.action != batch::Action::attach)
            break;
        auto code =
            attach ? attach(step.target,
                            [next, step](ToolPluginReceipt reply) { next(step, std::move(reply)); })
                   : Enqueue::closed;
        if (code == Enqueue::queued)
            return false;
        step = tx->settled(std::move(step), false,
                           code == Enqueue::invalid ? "No installed binding for this plugin"
                                                    : "Plugin attachment unavailable");
    }
    tx->body["attach_errors"]["_batch"] = "Plugin attachment batch failed";
    return true;
}
inline std::optional<batch::Step> publish(lease::access::exclusive_access<Catalogue> catalogue,
                                          lease::access::exclusive_access<Attempt> tx,
                                          plugin_observation::Snapshot prior,
                                          InstalledRegistryObservation observation,
                                          NativeToolExecutionHost::DiscoverPlugins discover) {
    if (tx->request.attach) {
        tx->body["new_first_party_plugins"] = Json::array();
        tx->body["attached_new_first_party_plugins"] = Json::array();
        tx->body["attach_errors"] = Json::object();
    }
    auto reject = [&](Json error) -> std::optional<batch::Step> {
        catalogue->status = "error";
        catalogue->errors = Json::array({std::move(error)});
        tx->body["scan_errors"] = catalogue->errors;
        return {};
    };
    if (auto* fault = std::get_if<InstalledLanguageFailure>(&observation))
        return reject({{"code", "plugin_scan_failed"},
                       {"stage", static_cast<int>(fault->stage)},
                       {"detail", fault->detail},
                       {"system", fault->system}});
    auto roster = std::get<p::Roster>(std::move(observation));
    std::map<std::string, p::Source> previous;
    for (auto& row : prior.roster.rows)
        previous.emplace(row.manifest.id, row.manifest.source);
    batch::Begin plan{1, batch::Mode::startup, {}, false, {}};
    std::vector<NativeToolExecutionHost::Discovery> candidates;
    std::size_t first = 0;
    for (auto& row : roster.rows) {
        auto& m = row.manifest;
        if (auto found = previous.find(m.id); found != previous.end() && found->second != m.source)
            return reject({{"code", "plugin_source_changed"}, {"plugin", m.id}});
        if (m.source == p::Source::first_party)
            ++first;
        if (m.source == p::Source::first_party && !previous.contains(m.id) &&
            !prior.live.contains(m.id) && m.id == m.module && !m.native_memory &&
            m.channel_types.empty() && !row.removal_pending && m.id != "dreaming" &&
            m.id != "bunshin" &&
            (m.requires_ports.empty() ||
             m.requires_ports == std::vector<std::string>{"core:control"}) &&
            m.id.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == m.id.npos)
            candidates.push_back({m.id,
                                  row.enabled,
                                  m.enabled_default,
                                  {m.version, m.requires_plugins, !m.requires_ports.empty()}});
        if (!tx->request.attach)
            continue;
        if (!row.removal_pending)
            plan.nodes.push_back({m.id, m.requires_plugins, m.requires_ports});
        if (m.source != p::Source::first_party || previous.contains(m.id))
            continue;
        tx->body["new_first_party_plugins"].push_back(m.id);
        if (row.enabled && !row.removal_pending && !prior.live.contains(m.id))
            tx->eligible.insert(m.id);
    }
    tx->body["first_party_discovered"] = first;
    tx->body["third_party_discovered"] = roster.rows.size() - first;
    // A missing file cannot evict the declaration of a still-owned generation.
    for (auto& old : prior.roster.rows)
        if (prior.live.contains(old.manifest.id) &&
            std::ranges::none_of(
                roster.rows, [&](auto const& row) { return row.manifest.id == old.manifest.id; }))
            roster.rows.push_back(std::move(old));
    if (!candidates.empty() && (!discover || !discover(std::move(candidates))))
        return reject({{"code", "plugin_registration_unavailable"}});
    catalogue->published.emplace(std::move(roster));
    catalogue->status = "ok";
    catalogue->errors = Json::array();
    if (!tx->request.attach)
        return batch::Step{};
    return tx->order.begin(std::move(plan));
}
}
