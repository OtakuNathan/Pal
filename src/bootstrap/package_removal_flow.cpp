#include "package_removal_flow.hpp"
namespace pal::native_v1::bootstrap::package_removal {
using E = rem::Effect;
Work::Result Work::apply() {
    if (auto* open = std::get_if<Open>(&action))
        return rem::open(std::move(open->root), std::move(open->distribution.source_root),
                         std::move(open->launch), stop);
    auto& work = std::get<Apply>(action);
    return work.transaction->perform(std::move(work.ticket), std::move(work.failure), stop);
}
void Flow::Access::joined(Joined result) const {
    owner->joined(std::move(result));
}
void Flow::Access::advance(rem::Receipt receipt) const {
    if (!owner->active_)
        return owner->ports_.report({"Late uninstall receipt", ESTALE});
    auto step = owner->active_->owner.receive(std::move(receipt));
    owner->dispatch(std::move(step));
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
        return ports_.report({"Stale uninstall worker completion", ESTALE});
    auto& a = *active_;
    if (auto* code = std::get_if<int>(&joined)) {
        pkg::Failure failure{"Uninstall worker unavailable", *code};
        if (!a.pending)
            return complete(std::move(failure));
        return dispatch(a.owner.receive({*a.pending, std::move(failure)}));
    }
    auto result = std::get<Work::Result>(std::move(joined));
    if (auto* receipt = std::get_if<rem::Receipt>(&result))
        return dispatch(a.owner.receive(std::move(*receipt)));
    auto opened = std::get<rem::Opened>(std::move(result));
    if (auto* failure = std::get_if<pkg::Failure>(&opened))
        return complete(std::move(*failure));
    if (auto* record = std::get_if<ir::Json>(&opened))
        return complete(std::move(*record));
    if (std::holds_alternative<pkg::InstallBusy>(opened))
        return complete(pkg::InstallBusy{});
    a.transaction.emplace(std::get<rem::Transaction>(std::move(opened)));
    dispatch(a.owner.begin(a.job));
}
void Flow::dispatch(rem::Step step) {
    if (std::holds_alternative<rem::Rejected>(step))
        return ports_.report({"Invalid uninstall continuation", ESTALE});
    auto& a = *active_;
    if (auto* closed = std::get_if<rem::Closed>(&step)) {
        if (closed->failure)
            return complete(std::move(*closed->failure));
        return complete(std::move(a.transaction->record));
    }
    auto ticket = std::get<rem::Ticket>(std::move(step));
    a.pending = ticket;
    if (ticket.effect == E::Reserve || ticket.effect == E::Detach || ticket.effect == E::Forget) {
        if (ticket.effect != E::Forget && a.stop.stop_requested())
            return dispatch(
                a.owner.receive({ticket, pkg::Failure{"Plugin removal cancelled", ECANCELED}}));
        auto code =
            ports_.change(ticket, a.transaction->id, [port = callback_](rem::Receipt result) {
                port->advance(std::move(result));
            });
        if (code != Enqueue::queued)
            dispatch(a.owner.receive(
                {ticket, pkg::Failure{"Plugin removal refused", static_cast<int>(code)}}));
        return;
    }
    Apply effect{lease::access::make_rw<lease::access::shared>(*a.transaction), ticket,
                 a.owner.failure()};
    auto code = ports_.worker(port_, {std::move(effect), a.stop},
                              [port = callback_](Joined reply) { port->joined(std::move(reply)); });
    if (code != Enqueue::queued)
        joined(static_cast<int>(code));
}
}
