#include "pal_native/bind_once.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_runtime.hpp"
#include <uv.h>
#include <chrono>
namespace pal::native_v1::bootstrap::package_runtime {
namespace {
double now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}
std::string identity() {
    unsigned char bytes[16];
    if (uv_random(nullptr, nullptr, bytes, sizeof bytes, 0, nullptr))
        return {};
    bytes[6] = (bytes[6] & 15) | 64;
    bytes[8] = (bytes[8] & 63) | 128;
    constexpr std::string_view digits = "0123456789abcdef";
    std::string id;
    id.reserve(32);
    for (auto byte : bytes) {
        id += digits[byte >> 4];
        id += digits[byte & 15];
    }
    return id;
}
}
void Service::Access::stored(job::Stored receipt) const {
    if (!(*writer_)->active_)
        return (*writer_)->report({"unexpected package write receipt"});
    auto step = (*writer_)->active_->owner.stored(transfer::move(receipt));
    (*writer_)->dispatch(transfer::move(step));
}
void Service::Access::attempted(std::string id, std::uint64_t ticket,
                                pkg::Preparation value) const {
    (*writer_)->attempted(transfer::move(id), ticket, transfer::move(value));
}
void Service::Access::timer(TimerReceipt receipt) const {
    (*writer_)->expire(receipt);
}
std::optional<pkg::Failure> Service::Access::notified(job::Notify notice,
                                                      package_completion::Origin origin,
                                                      std::function<void()> wake) const {
    if ((*writer_)->stopping_)
        return pkg::Failure{"Package completion delivery is stopping"};
    if (!(*writer_)->active_ || (*writer_)->active_->id != notice.id)
        return pkg::Failure{"stale package notice"};
    if (auto error = (*writer_)->notices_.enqueue(transfer::move(notice), transfer::move(origin)))
        return error;
    if ((*writer_)->notices_.next())
        wake();
    return {};
}
Notify Service::notifier(package_completion::Origin origin, std::function<void()> wake) {
    if (stopping_ || !wake || origin.turn.empty() || origin.route.scope.empty())
        return {};
    return [port = port_, origin = transfer::move(origin), wake = transfer::move(wake)](
               job::Notify notice) { return port->notified(transfer::move(notice), origin, wake); };
}
void Service::delivered(package_completion::Stamp stamp, std::string scope) {
    bool active = active_ && active_->id == stamp.job;
    notices_.delivered(transfer::move(stamp), transfer::move(scope), active);
}
void Service::Access::observed(Done done, pkg::Outcome result) const {
    --(*writer_)->pending_reads_;
    done(transfer::move(result));
    (*writer_)->signal_idle();
}
void Service::report(pkg::Failure failure) {
    ports_.report(transfer::move(failure));
}
void Service::signal_idle() {
    if (!busy() && ports_.idle)
        ports_.idle();
}
Enqueue Service::start(Request req, Done reply) {
    if (stopping_)
        return Enqueue::closed;
    if (active_)
        return Enqueue::full;
    if (!reply || !req.execute || !ports_.write || !ports_.report || !ports_.schedule ||
        !ports_.cancel || !ports_.read || req.wait_ms > 5000)
        return Enqueue::invalid;
    auto id = identity();
    if (id.empty())
        return Enqueue::full;
    auto wait = req.wait_ms;
    auto operation = std::exchange(req.operation, {});
    auto* pending = &active_.emplace(id, transfer::move(reply), transfer::move(req));
    auto step = pending->owner.begin(
        {transfer::move(id), transfer::move(operation), wait, bool(pending->notify), now()});
    if (std::holds_alternative<job::Rejected>(step.action)) {
        active_.reset();
        return Enqueue::invalid;
    }
    dispatch(transfer::move(step));
    return Enqueue::queued;
}
void Service::store(job::Write request) {
    auto revision = request.revision;
    auto code =
        ports_.write(writer_port_, transfer::move(request), [port = port_](job::Stored receipt) {
            port->stored(transfer::move(receipt));
        });
    if (code != Enqueue::queued)
        dispatch(
            active_->owner.stored({active_->id, revision, job::Publication::absent,
                                   pkg::Failure{"package write refused", static_cast<int>(code)}}));
}
void Service::launch(job::Launch request) {
    auto id = request.id;
    if (stopping_)
        return complete(transfer::move(id), pkg::Failure{"package manager is stopping"});
    if (request.wait_ms) {
        auto timer = ports_.schedule(
            request.wait_ms,
            ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerReceipt>{
                [port = port_](TimerReceipt receipt) noexcept { port->timer(receipt); }});
        if (timer.outcome != Enqueue::queued || !timer.identity)
            return complete(transfer::move(id), pkg::Failure{"package deadline unavailable"});
        active_->deadline = timer.identity;
    }
    auto wait = request.wait_ms;
    active_->launch.emplace(transfer::move(request));
    submit();
    if (!wait && active_ && active_->id == id && active_->owner.executing())
        dispatch(active_->owner.elapsed({transfer::move(id)}));
}
Enqueue Service::prepare(job::Prepare request, unsigned wait_ms, SubmitPrepare submit_work,
                         Notify notify, Done reply) {
    if (!submit_work)
        return Enqueue::invalid;
    std::stop_source stop;
    auto execute = [port = preparation_port_, submit_work = transfer::move(submit_work),
                    token = stop.get_token()](job::Launch launch, lane::PrepareDone done) {
        auto* operation = std::get_if<job::Prepare>(&launch.operation);
        if (!operation)
            return Enqueue::invalid;
        return submit_work(port, std::get<job::Prepare>(transfer::move(launch).operation), token,
                           transfer::move(done));
    };
    return start({transfer::move(request), wait_ms, transfer::move(execute), transfer::move(notify),
                  ff_static::bind_once([](std::stop_source stop) { stop.request_stop(); },
                                       transfer::move(stop))},
                 transfer::move(reply));
}
void Service::submit() {
    auto id = active_->id;
    if (stopping_)
        return complete(transfer::move(id), pkg::Failure{"package manager is stopping", ECANCELED});
    auto ticket = ++active_->ticket;
    // The submission port may deliver a synchronous refusal receipt.
    auto execute = *active_->execute;
    auto code = execute(*active_->launch, [port = port_, id, ticket](pkg::Preparation result) {
        port->attempted(id, ticket, transfer::move(result));
    });
    if (code != Enqueue::queued)
        attempted(transfer::move(id), ticket,
                  pkg::Failure{"package worker refused", static_cast<int>(code)});
}
void Service::attempted(std::string id, std::uint64_t ticket, pkg::Preparation value) {
    if (!active_ || id != active_->id || !active_->launch || active_->retry ||
        active_->ticket != ticket)
        return report({"stale package worker receipt"});
    if (std::holds_alternative<pkg::Failure>(value))
        return complete(transfer::move(id), std::get<pkg::Failure>(transfer::move(value)));
    if (std::holds_alternative<ir::Json>(value))
        return complete(transfer::move(id), std::get<ir::Json>(transfer::move(value)));
    if (stopping_)
        return complete(transfer::move(id), pkg::Failure{"package manager is stopping", ECANCELED});
    // Legacy install_lock retries at 100 ms. Release the worker between
    // attempts. Neither the caller's deadline nor the job identity changes.
    auto timer = ports_.schedule(
        100, ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerReceipt>{
                 [port = port_](TimerReceipt receipt) noexcept { port->timer(receipt); }});
    if (timer.outcome != Enqueue::queued || !timer.identity)
        return complete(transfer::move(id), pkg::Failure{"package lock retry unavailable",
                                                         static_cast<int>(timer.outcome)});
    active_->retry = timer.identity;
}
void Service::complete(std::string id, pkg::Outcome value) {
    if (!active_ || active_->id != id)
        return report({"stale package operation receipt"});
    auto attempt = active_->owner.completed({id, transfer::move(value), now()});
    auto* rejected = std::get_if<job::Rejected>(&attempt.action);
    auto step = (rejected && *rejected == job::Rejected::invalid)
                    ? active_->owner.completed(
                          {id, pkg::Failure{"invalid package operation result"}, now()})
                    : transfer::move(attempt);
    if (std::holds_alternative<job::Rejected>(step.action))
        return report({"duplicate package operation receipt"});
    active_->launch.reset();
    active_->execute.reset();
    active_->stop.reset();
    if (auto deadline = std::exchange(active_->deadline, 0))
        retire(deadline);
    dispatch(transfer::move(step));
}
void Service::dispatch(job::Step step) {
    if (step.storage_error)
        report(*step.storage_error);
    if (step.handle && active_->reply)
        std::exchange(active_->reply, {})(std::exchange(*step.handle, {}));
    if (std::holds_alternative<job::Write>(step.action))
        return store(std::get<job::Write>(transfer::move(step).action));
    if (std::holds_alternative<job::Launch>(step.action))
        return launch(std::get<job::Launch>(transfer::move(step).action));
    if (std::holds_alternative<job::Notify>(step.action)) {
        auto error = active_->notify(std::get<job::Notify>(transfer::move(step).action));
        auto settled = active_->owner.delivered({active_->id, transfer::move(error)});
        if (std::holds_alternative<job::Rejected>(settled.action))
            return dispatch(active_->owner.delivered(
                {active_->id, pkg::Failure{"invalid package delivery receipt"}}));
        return dispatch(transfer::move(settled));
    }
    if (auto* closed = std::get_if<job::Closed>(&step.action))
        return finish(std::exchange(closed->record, {}));
    if (std::holds_alternative<job::Unconfirmed>(step.action))
        return finish(*transfer::move(step).storage_error);
    if (std::holds_alternative<job::Rejected>(step.action))
        report({"stale package transition"});
}
void Service::finish(pkg::Outcome result) {
    auto id = std::exchange(active_->id, {});
    auto reply = std::exchange(active_->reply, {});
    active_.reset();
    notices_.producer_finished();
    auto waiters = std::exchange(waiters_, {});
    for (auto it = waiters.begin(); it != waiters.end(); ++it) {
        auto done = std::exchange(it->second, {});
        retire(it->first);
        if (auto* error = std::get_if<pkg::Failure>(&result))
            done(*error);
        else
            read({id}, transfer::move(done));
    }
    if (reply)
        reply(transfer::move(result));
    signal_idle();
}
void Service::retire(std::uint64_t id) {
    retiring_timers_.insert(id);
    if (!ports_.cancel(id))
        report({"package timer cancellation unconfirmed"});
}
void Service::expire(TimerReceipt receipt) {
    if (retiring_timers_.erase(receipt.identity))
        return signal_idle();
    if (active_ && receipt.identity && receipt.identity == active_->retry) {
        active_->retry = 0;
        if (receipt.disposition != TimerDisposition::due || stopping_)
            return complete(active_->id, pkg::Failure{"package lock wait interrupted", ECANCELED});
        return submit();
    }
    if (active_ && receipt.identity && receipt.identity == active_->deadline) {
        active_->deadline = 0;
        if (receipt.disposition == TimerDisposition::due)
            dispatch(active_->owner.elapsed({active_->id}));
        else if (receipt.disposition != TimerDisposition::shutdown) {
            report({"package deadline interrupted"});
            dispatch(active_->owner.elapsed({active_->id}));
        }
        return;
    }
    auto waiter = waiters_.extract(receipt.identity);
    if (waiter.empty())
        return;
    auto done = std::exchange(waiter.mapped(), {});
    if (receipt.disposition != TimerDisposition::due)
        return done(pkg::Failure{"package status wait interrupted"});
    read({active_->id}, transfer::move(done));
}
void Service::inspect(pkg::Jobs query, unsigned wait_ms, Done done) {
    if (stopping_ || !ports_.read)
        return done(pkg::Failure{"package manager is stopping"});
    if (wait_ms > 5000 || (wait_ms && (!query.id || !ports_.schedule || !ports_.cancel)))
        return done(pkg::Failure{"invalid package status wait"});
    if (!wait_ms || !active_ || query.id != active_->id)
        return read(transfer::move(query), transfer::move(done));
    auto timer = ports_.schedule(
        wait_ms, ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerReceipt>{
                     [port = port_](TimerReceipt receipt) noexcept { port->timer(receipt); }});
    if (timer.outcome != Enqueue::queued || !timer.identity)
        return done(pkg::Failure{"package status deadline unavailable"});
    waiters_.emplace(timer.identity, transfer::move(done));
}
void Service::read(pkg::Jobs query, Done done) {
    auto it = readers_.begin();
    while (it != readers_.end() && it->slot.busy())
        ++it;
    auto port = it == readers_.end() ? readers_.emplace_back().port : it->port;
    ++pending_reads_;
    auto code = ports_.read(transfer::move(port), transfer::move(query),
                            active_ ? std::optional{active_->id} : std::nullopt,
                            ff_static::bind_once(
                                [sink = port_](Done complete, pkg::Outcome value) {
                                    sink->observed(transfer::move(complete), transfer::move(value));
                                },
                                done));
    if (code != Enqueue::queued) {
        --pending_reads_;
        done(pkg::Failure{"package read refused", static_cast<int>(code)});
    }
}
void Service::stop() {
    if (std::exchange(stopping_, true))
        return;
    if (!active_ || !active_->launch)
        return;
    if (active_->stop)
        (*std::exchange(active_->stop, std::nullopt))();
    if (active_ && active_->retry) {
        auto id = active_->id;
        retire(std::exchange(active_->retry, 0));
        complete(transfer::move(id), pkg::Failure{"package manager is stopping", ECANCELED});
    }
}
}
