#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_removal_flow.hpp"
namespace pal::native_v1::bootstrap::package_removal {
using E = rem::Effect;
Work::Result Work::apply() {
    if (auto* open = std::get_if<Open>(&action))
        return rem::open(std::exchange(open->root, {}),
                         std::exchange(open->distribution.source_root, {}),
                         std::exchange(open->launch, {}), stop);
    auto* work = &std::get<Apply>(action);
    return work->transaction->perform(std::exchange(work->ticket, {}),
                                      std::exchange(work->failure, {}), stop);
}
void Flow::Access::joined(Joined result) const {
    (*writer_)->joined(transfer::move(result));
}
void Flow::Access::advance(rem::Receipt receipt) const {
    if (!(*writer_)->active_)
        return (*writer_)->ports_.report({"Late uninstall receipt", ESTALE});
    auto step = (*writer_)->active_->owner.receive(transfer::move(receipt));
    (*writer_)->dispatch(transfer::move(step));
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
        return ports_.report({"Stale uninstall worker completion", ESTALE});
    auto* a = &*active_;
    if (auto* code = std::get_if<int>(&joined)) {
        pkg::Failure failure{"Uninstall worker unavailable", *code};
        if (!a->pending)
            return complete(transfer::move(failure));
        return dispatch(a->owner.receive({*a->pending, transfer::move(failure)}));
    }
    auto result = std::get<Work::Result>(transfer::move(joined));
    if (std::holds_alternative<rem::Receipt>(result))
        return dispatch(a->owner.receive(std::get<rem::Receipt>(transfer::move(result))));
    auto opened = std::get<rem::Opened>(transfer::move(result));
    if (std::holds_alternative<pkg::Failure>(opened))
        return complete(std::get<pkg::Failure>(transfer::move(opened)));
    if (std::holds_alternative<ir::Json>(opened))
        return complete(std::get<ir::Json>(transfer::move(opened)));
    if (std::holds_alternative<pkg::InstallBusy>(opened))
        return complete(pkg::InstallBusy{});
    a->transaction.emplace(std::get<rem::Transaction>(transfer::move(opened)));
    dispatch(a->owner.begin(a->job));
}
void Flow::dispatch(rem::Step step) {
    if (std::holds_alternative<rem::Rejected>(step))
        return ports_.report({"Invalid uninstall continuation", ESTALE});
    auto* a = &*active_;
    if (auto* closed = std::get_if<rem::Closed>(&step)) {
        if (closed->failure)
            return complete(*std::exchange(closed->failure, std::nullopt));
        return complete(std::exchange(a->transaction->record, {}));
    }
    auto ticket = std::get<rem::Ticket>(transfer::move(step));
    a->pending.emplace(ticket);
    if (ticket.effect == E::Reserve || ticket.effect == E::Detach || ticket.effect == E::Forget) {
        if (ticket.effect != E::Forget && a->stop.stop_requested())
            return dispatch(
                a->owner.receive({ticket, pkg::Failure{"Plugin removal cancelled", ECANCELED}}));
        auto code =
            ports_.change(ticket, a->transaction->id, [port = callback_](rem::Receipt result) {
                port->advance(transfer::move(result));
            });
        if (code != Enqueue::queued)
            dispatch(a->owner.receive(
                {ticket, pkg::Failure{"Plugin removal refused", static_cast<int>(code)}}));
        return;
    }
    Apply effect{lease::access::make_rw<lease::access::shared>(*a->transaction), ticket,
                 a->owner.failure()};
    auto code =
        ports_.worker(port_, {transfer::move(effect), a->stop},
                      [port = callback_](Joined reply) { port->joined(transfer::move(reply)); });
    if (code != Enqueue::queued)
        joined(static_cast<int>(code));
}
}
