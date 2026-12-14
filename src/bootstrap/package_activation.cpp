#include "package_activation.hpp"
namespace pal::native_v1::bootstrap::package_activation {
using E = pub::Effect;
Scan::Result Scan::apply() {
    if (kind == pkg::Kind::provider) {
        auto channels = p::observe_channel_provider_roster(std::move(root));
        if (auto* fault = std::get_if<p::RosterFault>(&channels))
            return pkg::Failure{"Channel package discovery failed", fault->system};
        return std::get<p::RuntimeChannelRoster>(std::move(channels));
    }
    auto plugins = observe_installed_plugin_registry(std::move(root));
    if (auto* fault = std::get_if<InstalledLanguageFailure>(&plugins))
        return pkg::Failure{"Plugin package discovery failed", fault->system};
    return std::get<p::Roster>(std::move(plugins));
}
void Binding::release(std::string job) {
    if (!reserved())
        return;
    if (job_ != job || !ports_.gate.release(job))
        return ports_.report({"Package gate release refused", ESTALE});
    job_.clear();
}
void Binding::mount(flow::Change request, bool attach, flow::Changed result,
                    flow::ChangedDone done) {
    auto id = request.identity.id;
    auto live = ports_.members();
    auto found = live.find(id);
    if (found != live.end() && (found->second.cleanup_failed || found->second.preference_unknown))
        return done(pkg::Failure{"Package membership requires reconciliation", EBUSY});
    if (found == live.end() && attach)
        return done(pkg::Failure{"Package has no registered runtime binding", ENODEV});
    if (found == live.end() ||
        (found->second.attached == attach && request.ticket.effect != E::Cleanup))
        return done(std::move(result));
    auto action = attach ? ToolPluginAction::attach : ToolPluginAction::detach;
    auto code = ports_.gate.change(
        request.ticket.job, std::move(id), action,
        [done, attach, result = std::move(result)](ToolPluginReceipt receipt) mutable {
            if (!receipt.ok || receipt.attached != attach || receipt.preference_unknown ||
                receipt.reconciliation_only)
                return done(pkg::Failure{receipt.diagnostic.empty()
                                             ? "Package membership change unconfirmed"
                                             : std::move(receipt.diagnostic),
                                         EIO});
            done(std::move(result));
        });
    if (code != Enqueue::queued)
        done(pkg::Failure{"Package membership change unavailable", static_cast<int>(code)});
}
Enqueue Binding::change(flow::Change request, flow::ChangedDone done) {
    if (!done || !ports_.gate.reserve || !ports_.members || !ports_.scan || !ports_.publish)
        return Enqueue::invalid;
    auto effect = request.ticket.effect;
    auto id = request.identity.id;
    if (effect == E::Withdraw) {
        if (reserved() || !ports_.gate.reserve(request.ticket.job, id))
            return Enqueue::full;
        job_ = request.ticket.job;
        auto live = ports_.members();
        auto found = live.find(id);
        if (found != live.end() &&
            (!found->second.third_party || (request.identity.kind == pkg::Kind::provider) !=
                                               !found->second.channel_version.empty())) {
            done(pkg::Failure{"Package conflicts with another registration", EEXIST});
            return Enqueue::queued;
        }
        pub::Membership prior{request.replacing || found != live.end(),
                              found != live.end() && found->second.attached};
        mount(std::move(request), false, prior, std::move(done));
        return Enqueue::queued;
    }
    if (!reserved() || job_ != request.ticket.job)
        return Enqueue::invalid;
    if (effect == E::Cleanup) {
        mount(std::move(request), false, pub::Success{}, std::move(done));
        return Enqueue::queued;
    }
    if (effect != E::Activate && effect != E::Restore)
        return Enqueue::invalid;
    auto kind = request.identity.kind;
    return ports_.scan(scan_port_, kind,
                       [port = callback_, request = std::move(request),
                        done = std::move(done)](Scan::Result result) mutable {
                           port->scanned(std::move(request), std::move(done), std::move(result));
                       });
}
void Binding::Access::scanned(flow::Change request, flow::ChangedDone done,
                              Scan::Result result) const {
    owner->scanned(std::move(request), std::move(done), std::move(result));
}
void Binding::scanned(flow::Change request, flow::ChangedDone done, Scan::Result result) {
    if (job_ != request.ticket.job)
        return done(pkg::Failure{"Package scan lost its reservation", ESTALE});
    if (auto* failure = std::get_if<pkg::Failure>(&result))
        return done(std::move(*failure));
    bool restore = request.ticket.effect == E::Restore;
    auto id = request.identity.id;
    bool expect = !restore || request.prior.existed;
    bool enabled = false;
    if (auto* roster = std::get_if<p::Roster>(&result)) {
        auto found = std::ranges::find_if(roster->rows,
                                          [&](auto const& row) { return row.manifest.id == id; });
        if ((found != roster->rows.end()) != expect ||
            (expect &&
             (found->manifest.source != p::Source::third_party || found->removal_pending)))
            return done(pkg::Failure{"Plugin discovery disagrees with publication", EINVAL});
        if (expect)
            enabled = found->enabled;
        ports_.publish(std::move(*roster));
    } else {
        auto& channels = std::get<p::RuntimeChannelRoster>(result);
        auto found = std::ranges::find(channels, id, &p::RuntimeChannelManifest::id);
        if ((found != channels.end()) != expect)
            return done(pkg::Failure{"Provider discovery disagrees with publication", EINVAL});
        if (expect)
            enabled = found->enabled;
    }
    bool attach = restore ? request.prior.attached : request.prior.attach_after_scan(enabled);
    flow::Changed receipt = pub::Success{};
    if (!restore)
        receipt = attach ? pub::Activation::attached : pub::Activation::installed_inactive;
    mount(std::move(request), attach, std::move(receipt), std::move(done));
}
}
namespace pal::native_v1::bootstrap::package_activation {
Enqueue Binding::remove(pkg::removal::Ticket ticket, std::string id, package_removal::Done done) {
    namespace r = pkg::removal;
    if (!done || !ports_.gate.reserve || !ports_.gate.forget || !ports_.members || !ports_.scan ||
        !ports_.publish)
        return Enqueue::invalid;
    if (ticket.effect == r::Effect::Reserve) {
        if (reserved() || !ports_.gate.reserve(ticket.job, id))
            return Enqueue::full;
        job_ = ticket.job;
        auto live = ports_.members();
        auto it = live.find(id);
        if (it != live.end() && (!it->second.third_party || !it->second.channel_version.empty()))
            done({ticket, pkg::Failure{"Only community plugins may be removed", EINVAL}});
        else
            done({ticket, r::Success{}});
        return Enqueue::queued;
    }
    if (!reserved() || job_ != ticket.job)
        return Enqueue::invalid;
    if (ticket.effect == r::Effect::Detach) {
        auto live = ports_.members();
        auto it = live.find(id);
        if (it == live.end()) {
            done({ticket, r::Success{}});
            return Enqueue::queued;
        }
        return ports_.gate.change(
            job_, std::move(id), ToolPluginAction::detach,
            [ticket, done = std::move(done)](ToolPluginReceipt result) {
                if (result.ok && !result.attached && !result.preference_unknown &&
                    !result.reconciliation_only)
                    return done({ticket, r::Success{}});
                pkg::Failure failure{result.diagnostic.empty() ? "Plugin cleanup not confirmed"
                                                               : std::move(result.diagnostic),
                                     EIO};
                if (result.logical_unload_committed || result.changed || result.preference_unknown)
                    return done({ticket, r::CommittedError{std::move(failure)}});
                done({ticket, std::move(failure)});
            });
    }
    if (ticket.effect != r::Effect::Forget)
        return Enqueue::invalid;
    return ports_.scan(
        scan_port_, pkg::Kind::plugin,
        [port = callback_, ticket, id = std::move(id),
         done = std::move(done)](Scan::Result result) {
            if (auto* failure = std::get_if<pkg::Failure>(&result))
                return done({ticket, std::move(*failure)});
            auto* roster = std::get_if<p::Roster>(&result);
            if (!roster ||
                std::ranges::any_of(roster->rows,
                                    [&](auto const& row) { return row.manifest.id == id; }) ||
                !port->owner->ports_.gate.forget(ticket.job, id))
                return done(
                    {ticket, pkg::Failure{"Plugin registration removal unconfirmed", EBUSY}});
            port->owner->ports_.publish(std::move(*roster));
            done({ticket, r::Success{}});
        });
}
}
