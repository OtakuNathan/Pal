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
    if (!owner->active_)
        return owner->report({"unexpected package write receipt"});
    auto step = owner->active_->owner.stored(std::move(receipt));
    owner->dispatch(std::move(step));
}
void Service::Access::attempted(std::string id, std::uint64_t ticket,
                                pkg::Preparation value) const {
    owner->attempted(std::move(id), ticket, std::move(value));
}
void Service::Access::timer(TimerReceipt receipt) const {
    owner->expire(receipt);
}
std::optional<pkg::Failure> Service::Access::notified(job::Notify notice,
                                                      package_completion::Origin origin,
                                                      std::function<void()> wake) const {
    if (owner->stopping_)
        return pkg::Failure{"Package completion delivery is stopping"};
    if (!owner->active_ || owner->active_->id != notice.id)
        return pkg::Failure{"stale package notice"};
    if (auto error = owner->notices_.enqueue(std::move(notice), std::move(origin)))
        return error;
    if (owner->notices_.next())
        wake();
    return {};
}
Notify Service::notifier(package_completion::Origin origin, std::function<void()> wake) {
    if (stopping_ || !wake || origin.turn.empty() || origin.route.scope.empty())
        return {};
    return [port = port_, origin = std::move(origin), wake = std::move(wake)](job::Notify notice) {
        return port->notified(std::move(notice), origin, wake);
    };
}
void Service::delivered(package_completion::Stamp stamp, std::string scope) {
    bool active = active_ && active_->id == stamp.job;
    notices_.delivered(std::move(stamp), std::move(scope), active);
}
void Service::Access::observed(Done done, pkg::Outcome result) const {
    --owner->pending_reads_;
    done(std::move(result));
    owner->signal_idle();
}
void Service::report(pkg::Failure failure) {
    ports_.report(std::move(failure));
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
    auto& pending = active_.emplace();
    pending.id = id;
    pending.reply = std::move(reply);
    pending.execute = std::move(req.execute);
    pending.notify = std::move(req.notify);
    pending.stop = std::move(req.stop);
    auto step = pending.owner.begin(
        {std::move(id), std::move(req.operation), req.wait_ms, bool(pending.notify), now()});
    if (std::holds_alternative<job::Rejected>(step.action)) {
        active_.reset();
        return Enqueue::invalid;
    }
    dispatch(std::move(step));
    return Enqueue::queued;
}
void Service::store(job::Write request) {
    auto revision = request.revision;
    auto code = ports_.write(writer_port_, std::move(request), [port = port_](job::Stored receipt) {
        port->stored(std::move(receipt));
    });
    if (code != Enqueue::queued)
        dispatch(
            active_->owner.stored({active_->id, revision, job::Publication::absent,
                                   pkg::Failure{"package write refused", static_cast<int>(code)}}));
}
void Service::launch(job::Launch request) {
    auto id = request.id;
    if (stopping_)
        return complete(std::move(id), pkg::Failure{"package manager is stopping"});
    if (request.wait_ms) {
        auto timer =
            ports_.schedule(request.wait_ms, [port = port_](TimerReceipt receipt) noexcept {
                port->timer(receipt);
            });
        if (timer.outcome != Enqueue::queued || !timer.identity)
            return complete(std::move(id), pkg::Failure{"package deadline unavailable"});
        active_->deadline = timer.identity;
    }
    auto wait = request.wait_ms;
    active_->launch.emplace(std::move(request));
    submit();
    if (!wait && active_ && active_->id == id && active_->owner.executing())
        dispatch(active_->owner.elapsed({std::move(id)}));
}
Enqueue Service::prepare(job::Prepare request, unsigned wait_ms, SubmitPrepare submit_work,
                         Notify notify, Done reply) {
    if (!submit_work)
        return Enqueue::invalid;
    std::stop_source stop;
    auto execute = [port = preparation_port_, submit_work = std::move(submit_work),
                    token = stop.get_token()](job::Launch launch, lane::PrepareDone done) {
        auto* operation = std::get_if<job::Prepare>(&launch.operation);
        if (!operation)
            return Enqueue::invalid;
        return submit_work(port, std::move(*operation), token, std::move(done));
    };
    return start({std::move(request), wait_ms, std::move(execute), std::move(notify),
                  [stop = std::move(stop)]() mutable { stop.request_stop(); }},
                 std::move(reply));
}
void Service::submit() {
    auto id = active_->id;
    if (stopping_)
        return complete(std::move(id), pkg::Failure{"package manager is stopping", ECANCELED});
    auto ticket = ++active_->ticket;
    // The submission port may deliver a synchronous refusal receipt.
    auto execute = active_->execute;
    auto code = execute(*active_->launch, [port = port_, id, ticket](pkg::Preparation result) {
        port->attempted(id, ticket, std::move(result));
    });
    if (code != Enqueue::queued)
        attempted(std::move(id), ticket,
                  pkg::Failure{"package worker refused", static_cast<int>(code)});
}
void Service::attempted(std::string id, std::uint64_t ticket, pkg::Preparation value) {
    if (!active_ || id != active_->id || !active_->launch || active_->retry ||
        active_->ticket != ticket)
        return report({"stale package worker receipt"});
    if (auto* failure = std::get_if<pkg::Failure>(&value))
        return complete(std::move(id), std::move(*failure));
    if (auto* result = std::get_if<ir::Json>(&value))
        return complete(std::move(id), std::move(*result));
    if (stopping_)
        return complete(std::move(id), pkg::Failure{"package manager is stopping", ECANCELED});
    // Legacy install_lock retries at 100 ms. Release the worker between
    // attempts. Neither the caller's deadline nor the job identity changes.
    auto timer = ports_.schedule(
        100, [port = port_](TimerReceipt receipt) noexcept { port->timer(receipt); });
    if (timer.outcome != Enqueue::queued || !timer.identity)
        return complete(std::move(id), pkg::Failure{"package lock retry unavailable",
                                                    static_cast<int>(timer.outcome)});
    active_->retry = timer.identity;
}
void Service::complete(std::string id, pkg::Outcome value) {
    if (!active_ || active_->id != id)
        return report({"stale package operation receipt"});
    auto step = active_->owner.completed({id, std::move(value), now()});
    if (auto* rejected = std::get_if<job::Rejected>(&step.action);
        rejected && *rejected == job::Rejected::invalid)
        step =
            active_->owner.completed({id, pkg::Failure{"invalid package operation result"}, now()});
    if (std::holds_alternative<job::Rejected>(step.action))
        return report({"duplicate package operation receipt"});
    active_->launch.reset();
    active_->execute = {};
    active_->stop = {};
    if (auto deadline = std::exchange(active_->deadline, 0))
        retire(deadline);
    dispatch(std::move(step));
}
void Service::dispatch(job::Step step) {
    if (step.storage_error)
        report(*step.storage_error);
    if (step.handle && active_->reply)
        std::exchange(active_->reply, {})(std::move(*step.handle));
    if (auto* write = std::get_if<job::Write>(&step.action))
        return store(std::move(*write));
    if (auto* launch_job = std::get_if<job::Launch>(&step.action))
        return launch(std::move(*launch_job));
    if (auto* notice = std::get_if<job::Notify>(&step.action)) {
        auto error = active_->notify(std::move(*notice));
        auto settled = active_->owner.delivered({active_->id, std::move(error)});
        if (std::holds_alternative<job::Rejected>(settled.action))
            settled = active_->owner.delivered(
                {active_->id, pkg::Failure{"invalid package delivery receipt"}});
        return dispatch(std::move(settled));
    }
    if (auto* closed = std::get_if<job::Closed>(&step.action))
        return finish(std::move(closed->record));
    if (std::holds_alternative<job::Unconfirmed>(step.action))
        return finish(std::move(*step.storage_error));
    if (std::holds_alternative<job::Rejected>(step.action))
        report({"stale package transition"});
}
void Service::finish(pkg::Outcome result) {
    auto id = std::move(active_->id);
    auto reply = std::move(active_->reply);
    active_.reset();
    notices_.producer_finished();
    auto waiters = std::exchange(waiters_, {});
    for (auto& [timer, done] : waiters) {
        retire(timer);
        if (auto* error = std::get_if<pkg::Failure>(&result))
            done(*error);
        else
            read({id}, std::move(done));
    }
    if (reply)
        reply(std::move(result));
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
    auto done = std::move(waiter.mapped());
    if (receipt.disposition != TimerDisposition::due)
        return done(pkg::Failure{"package status wait interrupted"});
    read({active_->id}, std::move(done));
}
void Service::inspect(pkg::Jobs query, unsigned wait_ms, Done done) {
    if (stopping_ || !ports_.read)
        return done(pkg::Failure{"package manager is stopping"});
    if (wait_ms > 5000 || (wait_ms && (!query.id || !ports_.schedule || !ports_.cancel)))
        return done(pkg::Failure{"invalid package status wait"});
    if (!wait_ms || !active_ || query.id != active_->id)
        return read(std::move(query), std::move(done));
    auto timer = ports_.schedule(
        wait_ms, [port = port_](TimerReceipt receipt) noexcept { port->timer(receipt); });
    if (timer.outcome != Enqueue::queued || !timer.identity)
        return done(pkg::Failure{"package status deadline unavailable"});
    waiters_.emplace(timer.identity, std::move(done));
}
void Service::read(pkg::Jobs query, Done done) {
    auto it = std::ranges::find_if(readers_, [](auto const& row) { return !row.slot.busy(); });
    auto port = it == readers_.end() ? readers_.emplace_back().port : it->port;
    ++pending_reads_;
    auto code = ports_.read(std::move(port), std::move(query),
                            active_ ? std::optional{active_->id} : std::nullopt,
                            [sink = port_, done](pkg::Outcome value) mutable {
                                sink->observed(std::move(done), std::move(value));
                            });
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
        std::exchange(active_->stop, {})();
    if (active_ && active_->retry) {
        auto id = active_->id;
        retire(std::exchange(active_->retry, 0));
        complete(std::move(id), pkg::Failure{"package manager is stopping", ECANCELED});
    }
}
}
