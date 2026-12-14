#include "package_publication.hpp"
namespace pal::native_v1::bootstrap::package_publication {
using E = pub::Effect;
Work::Result Work::apply() {
    if (auto* open = std::get_if<Open>(&action))
        return pub::open(std::move(open->root), std::move(open->distribution),
                         std::move(open->launch), stop);
    auto& request = std::get<Apply>(action);
    if (auto* ticket = std::get_if<pub::Ticket>(&request.action))
        return request.transaction->perform(std::move(*ticket), request.activation, stop);
    return request.transaction->finish(std::get<pub::Closed>(std::move(request.action)));
}
void Flow::Access::joined(Joined value) const {
    owner->joined(std::move(value));
}
void Flow::Access::changed(pub::Ticket ticket, Changed value) const {
    owner->changed(std::move(ticket), std::move(value));
}
Enqueue Flow::start(Open input, std::stop_token stop, lane::PrepareDone done) {
    if (active_)
        return Enqueue::full;
    if (!done || !ports_.worker || !ports_.change || !ports_.release || !ports_.report ||
        !pkg::job_id(input.launch.id))
        return Enqueue::invalid;
    auto& a = active_.emplace();
    a.job = input.launch.id;
    a.stop = stop;
    a.done = std::move(done);
    auto code = ports_.worker(port_, {std::move(input), stop}, [port = callback_](Joined receipt) {
        port->joined(std::move(receipt));
    });
    if (code != Enqueue::queued)
        active_.reset();
    return code;
}
void Flow::complete(pkg::Preparation result) {
    auto done = std::move(active_->done);
    if (active_->transaction)
        ports_.release(active_->job);
    active_.reset();
    done(std::move(result));
}
void Flow::joined(Joined joined) {
    if (!active_)
        return ports_.report({"Stale package worker completion", ESTALE});
    auto& a = *active_;
    if (auto* code = std::get_if<int>(&joined)) {
        pkg::Failure error{"Package worker submission failed", *code};
        if (a.pending)
            return dispatch(a.owner.receive({*a.pending, std::move(error)}));
        if (a.transaction)
            error.diagnostic += "; final cleanup or record unconfirmed";
        return complete(std::move(error));
    }
    auto result = std::get<Work::Result>(std::move(joined));
    if (auto* opened = std::get_if<pub::Opened>(&result)) {
        if (auto* failure = std::get_if<pkg::Failure>(opened))
            return complete(std::move(*failure));
        if (auto* ready = std::get_if<ir::Json>(opened))
            return complete(std::move(*ready));
        if (std::holds_alternative<pkg::InstallBusy>(*opened))
            return complete(pkg::InstallBusy{});
        a.transaction.emplace(std::get<pub::Transaction>(std::move(*opened)));
        return dispatch(a.owner.begin(a.job));
    }
    if (auto* receipt = std::get_if<pub::Receipt>(&result))
        return dispatch(a.owner.receive(std::move(*receipt)));
    auto outcome = std::get<pkg::Outcome>(std::move(result));
    if (auto* failure = std::get_if<pkg::Failure>(&outcome))
        return complete(std::move(*failure));
    complete(std::get<ir::Json>(std::move(outcome)));
}
void Flow::changed(pub::Ticket ticket, Changed value) {
    if (!active_ || !active_->pending || active_->job != ticket.job ||
        active_->pending->effect != ticket.effect)
        return ports_.report({"Stale package owner receipt", ESTALE});
    auto& a = *active_;
    pub::Receipt receipt{ticket, pub::Success{}};
    if (auto* failure = std::get_if<pkg::Failure>(&value))
        receipt.result = std::move(*failure);
    else if (ticket.effect == E::Withdraw && std::holds_alternative<pub::Membership>(value))
        a.prior = std::get<pub::Membership>(value);
    else if (ticket.effect == E::Activate && std::holds_alternative<pub::Activation>(value))
        a.activation = std::get<pub::Activation>(value);
    else if (!((ticket.effect == E::Restore || ticket.effect == E::Cleanup) &&
               std::holds_alternative<pub::Success>(value)))
        receipt.result = pkg::Failure{"Invalid package owner receipt", EPROTO};
    dispatch(a.owner.receive(std::move(receipt)));
}
void Flow::dispatch(pub::Step step) {
    if (std::holds_alternative<pub::Rejected>(step))
        return ports_.report({"Invalid package continuation", ESTALE});
    auto& a = *active_;
    a.pending.reset();
    // The record worker already performed the last fallible effect. Do not
    // make its acknowledgement depend on admitting a second worker.
    if (auto* closed = std::get_if<pub::Closed>(&step); closed && closed->activated) {
        if (closed->confirmed())
            return complete(std::move(a.transaction->candidate.record));
        return complete(std::move(closed->issues.front().failure));
    }
    if (auto* ticket = std::get_if<pub::Ticket>(&step)) {
        a.pending = *ticket;
        if (ticket->effect == E::Withdraw && a.stop.stop_requested())
            return changed(*ticket, pkg::Failure{"Package installation cancelled", ECANCELED});
        if (ticket->effect != E::Publish && ticket->effect != E::Revert &&
            ticket->effect != E::Record) {
            auto code = ports_.change({*ticket, a.transaction->candidate.identity, a.prior,
                                       a.transaction->files.prior.valid()},
                                      [port = callback_, target = *ticket](Changed receipt) {
                                          port->changed(target, std::move(receipt));
                                      });
            if (code != Enqueue::queued)
                changed(*ticket,
                        pkg::Failure{"Package owner refused transition", static_cast<int>(code)});
            return;
        }
    }
    Apply effect{lease::access::make_rw<lease::access::shared>(*a.transaction), {}, a.activation};
    if (a.pending)
        effect.action = *a.pending;
    else
        effect.action = std::get<pub::Closed>(std::move(step));
    auto code =
        ports_.worker(port_, {std::move(effect), a.stop},
                      [port = callback_](Joined receipt) { port->joined(std::move(receipt)); });
    if (code != Enqueue::queued)
        joined(static_cast<int>(code));
}
}
