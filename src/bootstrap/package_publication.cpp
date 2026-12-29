#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_publication.hpp"
namespace pal::native_v1::bootstrap::package_publication {
using E = pub::Effect;
Work::Result Work::apply() {
    if (auto* open = std::get_if<Open>(&action))
        return pub::open(std::exchange(open->root, {}), std::exchange(open->distribution, {}),
                         std::exchange(open->launch, {}), stop);
    auto* request = &std::get<Apply>(action);
    if (auto* ticket = std::get_if<pub::Ticket>(&request->action))
        return request->transaction->perform(std::exchange(*ticket, {}), request->activation, stop);
    return request->transaction->finish(std::get<pub::Closed>(std::exchange(request->action, {})));
}
void Flow::Access::joined(Joined value) const {
    (*writer_)->joined(transfer::move(value));
}
void Flow::Access::changed(pub::Ticket ticket, Changed value) const {
    (*writer_)->changed(transfer::move(ticket), transfer::move(value));
}
Enqueue Flow::start(Open input, std::stop_token stop, lane::PrepareDone done) {
    if (active_)
        return Enqueue::full;
    if (!done || !ports_.worker || !ports_.change || !ports_.release || !ports_.report ||
        !pkg::job_id(input.launch.id))
        return Enqueue::invalid;
    active_.emplace(input.launch.id, stop, transfer::move(done));
    auto code =
        ports_.worker(port_, {transfer::move(input), stop}, [port = callback_](Joined receipt) {
            port->joined(transfer::move(receipt));
        });
    if (code != Enqueue::queued)
        active_.reset();
    return code;
}
void Flow::complete(pkg::Preparation result) {
    auto done = std::exchange(active_->done, {});
    if (active_->transaction)
        ports_.release(active_->job);
    active_.reset();
    done(transfer::move(result));
}
void Flow::joined(Joined joined) {
    if (!active_)
        return ports_.report({"Stale package worker completion", ESTALE});
    auto* a = &*active_;
    if (auto* code = std::get_if<int>(&joined)) {
        pkg::Failure error{"Package worker submission failed", *code};
        if (a->pending)
            return dispatch(a->owner.receive({*a->pending, transfer::move(error)}));
        if (a->transaction)
            error.diagnostic += "; final cleanup or record unconfirmed";
        return complete(transfer::move(error));
    }
    auto result = std::get<Work::Result>(transfer::move(joined));
    if (auto* opened = std::get_if<pub::Opened>(&result)) {
        if (auto* failure = std::get_if<pkg::Failure>(opened))
            return complete(std::exchange(*failure, {}));
        if (auto* ready = std::get_if<ir::Json>(opened))
            return complete(std::exchange(*ready, {}));
        if (std::holds_alternative<pkg::InstallBusy>(*opened))
            return complete(pkg::InstallBusy{});
        a->transaction.emplace(
            std::get<pub::Transaction>(std::get<pub::Opened>(transfer::move(result))));
        return dispatch(a->owner.begin(a->job));
    }
    if (std::holds_alternative<pub::Receipt>(result))
        return dispatch(a->owner.receive(std::get<pub::Receipt>(transfer::move(result))));
    auto outcome = std::get<pkg::Outcome>(transfer::move(result));
    if (std::holds_alternative<pkg::Failure>(outcome))
        return complete(std::get<pkg::Failure>(transfer::move(outcome)));
    complete(std::get<ir::Json>(transfer::move(outcome)));
}
void Flow::changed(pub::Ticket ticket, Changed value) {
    if (!active_ || !active_->pending || active_->job != ticket.job ||
        active_->pending->effect != ticket.effect)
        return ports_.report({"Stale package owner receipt", ESTALE});
    auto* a = &*active_;
    pub::Receipt receipt{ticket, pub::Success{}};
    if (std::holds_alternative<pkg::Failure>(value))
        receipt.result.emplace<pkg::Failure>(std::get<pkg::Failure>(transfer::move(value)));
    else if (ticket.effect == E::Withdraw && std::holds_alternative<pub::Membership>(value))
        a->prior.emplace(std::get<pub::Membership>(value));
    else if (ticket.effect == E::Activate && std::holds_alternative<pub::Activation>(value))
        a->activation = std::get<pub::Activation>(value);
    else if (!((ticket.effect == E::Restore || ticket.effect == E::Cleanup) &&
               std::holds_alternative<pub::Success>(value)))
        receipt.result.emplace<pkg::Failure>(pkg::Failure{"Invalid package owner receipt", EPROTO});
    dispatch(a->owner.receive(transfer::move(receipt)));
}
void Flow::dispatch(pub::Step step) {
    if (std::holds_alternative<pub::Rejected>(step))
        return ports_.report({"Invalid package continuation", ESTALE});
    auto* a = &*active_;
    a->pending.reset();
    // The record worker already performed the last fallible effect. Do not
    // make its acknowledgement depend on admitting a second worker.
    if (auto* closed = std::get_if<pub::Closed>(&step); closed && closed->activated) {
        if (closed->confirmed())
            return complete(std::exchange(a->transaction->candidate.record, {}));
        return complete(std::exchange(closed->issues.front().failure, {}));
    }
    if (auto* ticket = std::get_if<pub::Ticket>(&step)) {
        a->pending.emplace(*ticket);
        if (ticket->effect == E::Withdraw && a->stop.stop_requested())
            return changed(*ticket, pkg::Failure{"Package installation cancelled", ECANCELED});
        if (ticket->effect != E::Publish && ticket->effect != E::Revert &&
            ticket->effect != E::Record) {
            auto code = ports_.change({*ticket, a->transaction->candidate.identity,
                                       a->prior.value_or(pub::Membership{}),
                                       a->transaction->files.prior.valid()},
                                      [port = callback_, target = *ticket](Changed receipt) {
                                          port->changed(target, transfer::move(receipt));
                                      });
            if (code != Enqueue::queued)
                changed(*ticket,
                        pkg::Failure{"Package owner refused transition", static_cast<int>(code)});
            return;
        }
    }
    Apply effect{lease::access::make_rw<lease::access::shared>(*a->transaction), {}, a->activation};
    if (a->pending)
        effect.action.emplace<pub::Ticket>(*a->pending);
    else
        effect.action.emplace<pub::Closed>(std::get<pub::Closed>(transfer::move(step)));
    auto code =
        ports_.worker(port_, {transfer::move(effect), a->stop}, [port = callback_](Joined receipt) {
            port->joined(transfer::move(receipt));
        });
    if (code != Enqueue::queued)
        joined(static_cast<int>(code));
}
}
