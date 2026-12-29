#include <pal_native/transfer.hpp>
#include <utility>
#include <pal_native/loop_commands.hpp>
#include <pal_native/interop/uv/handle.hpp>
#include <pal_native/interop/posix/open/file.hpp>
#include <charconv>
#include <lease/lease.hpp>
#include <pal_native/json_write.hpp>
#include "package_removal.hpp"
#include "package_publication.hpp"
#include "package_files.hpp"
#include "package_switch.hpp"
#include "package_observation.hpp"
#include "package_prepare.hpp"
#include "package_artifact.hpp"
#include "package_candidate.hpp"
#include "package_runtime.hpp"
#include <uv.h>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>
#include <sys/file.h>
using namespace pal::native_v1;
namespace pkg = pal::native_v1::config::packages;
using namespace pkg::job;
namespace fs = std::filesystem;
namespace lane = pal::native_v1::bootstrap::plugin_inventory_work;
namespace publication = pkg::publication;
namespace removal = pkg::removal;
static void removal_test() {
    using E = removal::Effect;
    for (auto failed :
         {E::Reserve, E::Intent, E::Detach, E::Retire, E::Forget, E::Finalize, E::Done})
        for (bool committed : {false, true})
            for (bool recovery_error : {false, true}) {
                removal::Owner owner;
                auto job = std::string(32, 'c');
                auto step = owner.begin(job);
                bool undo = false, recover = false;
                while (auto* ticket = std::get_if<removal::Ticket>(&step)) {
                    auto current = *ticket;
                    auto effect = current.effect;
                    assert(std::get<removal::Rejected>(owner.receive(
                               {{std::string(32, 'a'), effect}, removal::Success{}})) ==
                           removal::Rejected::stale);
                    if (effect != E::Detach)
                        assert(std::get<removal::Rejected>(owner.receive(
                                   {current, removal::CommittedError{{"invalid"}}})) ==
                               removal::Rejected::invalid);
                    removal::Receipt receipt{current, removal::Success{}};
                    if (effect == failed) {
                        if (effect == E::Detach && committed)
                            receipt.result.emplace<removal::CommittedError>(
                                removal::CommittedError{{"failed", EIO}});
                        else
                            receipt.result.emplace<pkg::Failure>(pkg::Failure{"failed", EIO});
                    }
                    if (effect == E::Recover || effect == E::Undo) {
                        assert(owner.failure()->system == EIO);
                        undo = effect == E::Undo;
                        recover = !undo;
                        if (recovery_error)
                            receipt.result.emplace<pkg::Failure>(
                                pkg::Failure{"unconfirmed", ENOSPC});
                    }
                    lease::access::make_rw(step).assign(owner.receive(receipt));
                    assert(std::get<removal::Rejected>(owner.receive(receipt)) ==
                           removal::Rejected::stale);
                }
                auto result = std::get<removal::Closed>(step);
                assert(bool(result.failure) == (failed != E::Done));
                assert(undo == (failed == E::Intent || (failed == E::Detach && !committed)));
                assert(recover == (failed == E::Retire || failed == E::Forget ||
                                   failed == E::Finalize || (failed == E::Detach && committed)));
                if (result.failure)
                    assert(
                        result.failure->diagnostic ==
                        ((undo || recover) && recovery_error ? "failed; unconfirmed" : "failed"));
            }
}
static void files_test(std::string root, bool plugin, bool prior) {
    using S = publication::Effect;
    using T = publication::Ticket;
    using Ok = publication::Success;
    std::string job(32, 'a');
    auto kind = plugin ? "plugin" : "provider";
    auto target = root + (plugin ? "/plugins/community/demo" : "/channel/providers/demo");
    auto archive = root + "/packages/previous/" + kind + "/demo";
    Json record = {{"kind", kind},
                   {"id", "demo"},
                   {"version", "2"},
                   {"environment", nullptr},
                   {"sha256", std::string(64, 'f')}};
    publication::Input input{job,
                             root,
                             {plugin ? pkg::Kind::plugin : pkg::Kind::provider, "demo"},
                             {{"sub/module.py", "new"}},
                             record};
    std::error_code ec;
    assert(fs::create_directories(root, ec));
    if (prior) {
        assert(fs::create_directories(target, ec));
        std::ofstream(target + "/old") << "old";
    }
    std::stop_source stop;
    stop.request_stop();
    assert(std::get<pkg::Failure>(publication::stage_files(input, stop.get_token())).system ==
           ECANCELED);
    assert(fs::is_empty(archive, ec) && !ec);
    auto unsafe = input;
    unsafe.host.emplace("../unexpected", "x");
    assert(std::get<pkg::Failure>(publication::stage_files(unsafe)).system == EINVAL);
    assert(fs::is_empty(archive, ec) && !ec);
    auto files = std::get<publication::Files>(publication::stage_files(input));
    auto backup = archive + "/" + files.name;
    assert(fs::exists(target, ec) == prior);
    auto ticket = T{job, S::Publish};
    assert(
        std::get<pkg::Failure>(files.exchange({std::string(32, 'b'), S::Publish}).result).system ==
        ESTALE);
    assert(std::holds_alternative<Ok>(files.exchange(ticket).result));
    assert(std::get<pkg::Failure>(files.exchange(ticket).result).system == ESTALE);
    auto refused = files.discard_candidate();
    assert(refused && refused->system == ESTALE);
    assert(fs::exists(backup + "/old", ec) == prior && fs::exists(target + "/sub/module.py", ec));
    std::ifstream stream(target + "/.pal-package.json");
    std::string bytes(std::istreambuf_iterator<char>{stream}, {});
    Json expected = {{"id", "demo"},
                     {"kind", kind},
                     {"version", "2"},
                     {"sha256", std::string(64, 'f')},
                     {"environment", nullptr}};
    assert(bytes == expected.dump(2) + "\n");
    fs::rename(target, target + "-moved", ec);
    assert(!ec && fs::create_directory(target, ec));
    assert(std::get<pkg::Failure>(files.exchange({job, S::Revert}).result).system == ESTALE);
    assert(fs::is_empty(target, ec) && fs::remove(target, ec));
    fs::rename(target + "-moved", target, ec);
    assert(!ec && std::holds_alternative<Ok>(files.exchange({job, S::Revert}).result));
    assert(fs::exists(target, ec) == prior && fs::exists(target + "/old", ec) == prior);
    fs::create_directory_symlink(root, backup + "/outside", ec);
    assert(!ec && !files.discard_candidate());
    assert(fs::is_empty(archive, ec) && !ec);
}
static void switch_test() {
    using S = publication::Effect;
    using E = publication::Event;
    using T = publication::Ticket;
    using R = publication::Rejected;
    using Ok = publication::Success;
    auto check = [](std::initializer_list<std::pair<S, E>> path, bool installed, bool activated) {
        publication::Owner owner;
        std::string id(32, 'a');
        assert(std::get<R>(owner.begin("bad")) == R::invalid);
        auto step = owner.begin(id);
        assert(std::get<R>(owner.begin(id)) == R::invalid);
        std::vector<S> errors;
        for (auto [effect, event] : path) {
            auto ticket = std::get<T>(step);
            assert(ticket.job == id && ticket.effect == effect);
            assert(std::get<R>(owner.receive({{std::string(32, 'b'), effect}, Ok{}})) == R::stale);
            pkg::Failure error{"io", EIO};
            publication::Receipt receipt{ticket, Ok{}};
            if (effect != S::Publish && effect != S::Revert)
                assert(std::get<R>(owner.receive({ticket, publication::AppliedError{error}})) ==
                       R::invalid);
            if (event != E::Ok)
                errors.push_back(effect);
            if (event == E::Fail)
                receipt.result.emplace<pkg::Failure>(error);
            if (event == E::AppliedError)
                receipt.result.emplace<publication::AppliedError>(publication::AppliedError{error});
            lease::access::make_rw(step).assign(owner.receive(receipt));
            assert(std::get<R>(owner.receive(receipt)) == R::stale);
        }
        auto result = std::get<publication::Closed>(step);
        assert(result.installed == installed && result.activated == activated &&
               result.confirmed() == errors.empty());
        assert(result.issues.size() == errors.size());
        for (size_t i = 0; i < errors.size(); ++i)
            assert(result.issues[i].effect == errors[i] && result.issues[i].failure.system == EIO);
    };
    auto w = std::pair{S::Withdraw, E::Ok}, p = std::pair{S::Publish, E::Ok},
         a = std::pair{S::Activate, E::Fail}, c = std::pair{S::Cleanup, E::Ok};
    check({{S::Withdraw, E::Fail}}, false, false);
    check({w, p, a, {S::Cleanup, E::Fail}}, true, false);
    check({w, p, a, c, {S::Revert, E::Fail}}, true, false);
    check({w, {S::Publish, E::AppliedError}, {S::Revert, E::Fail}}, true, false);
    for (auto end : {E::Ok, E::Fail}) {
        check({w, p, {S::Activate, E::Ok}, {S::Record, end}}, true, true);
        check({w, {S::Publish, E::Fail}, {S::Restore, end}}, false, false);
        for (auto revert : {E::Ok, E::AppliedError}) {
            check({w, p, a, c, {S::Revert, revert}, {S::Restore, end}}, false, false);
            check({w, {S::Publish, E::AppliedError}, {S::Revert, revert}, {S::Restore, end}}, false,
                  false);
        }
    }
}
struct Mailbox {
    uv_thread_t thread = uv_thread_self();
    std::optional<Stored> receipt;
    LoopCommands<Mailbox> commands{lease::access::make_rw(*this)};
    auto writer() const {
        return [box = commands.port()](Stored value) {
            box->call<&Mailbox::post>(transfer::move(value));
        };
    }
    void post(Stored value) {
        auto current = uv_thread_self();
        assert(uv_thread_equal(&thread, &current) && !receipt);
        receipt.emplace(transfer::move(value));
    }
};
static Stored write_job(std::string root, Write request) {
    uv_loop_t loop{};
    lane::WorkQueue queue{&loop};
    assert(uv_loop_init(&loop) == 0);
    lane::WriteSlot slot;
    Mailbox box;
    auto port = slot.port();
    auto done = box.writer();
    assert(lane::submit_write(queue.port(), port, root, request, done) ==
           pal::native_v1::Enqueue::queued);
    assert(!box.receipt);
    assert(lane::submit_write(queue.port(), port, root, request, done) ==
           pal::native_v1::Enqueue::full);
    assert(uv_run(&loop, UV_RUN_DEFAULT) == 0 && box.receipt);
    assert(uv_loop_close(&loop) == 0);
    return std::exchange(box.receipt, {}).value();
}
static void check(std::string root, std::string id, bool failure, bool bound, bool notify_error,
                  int timing) {
    Owner owner;
    auto opening = std::get<Write>(
        owner.begin({id, Prepare{"sample", pkg::Kind::plugin}, 1000, bound, 1.0}).action);
    assert(owner.active());
    assert(std::get<Rejected>(owner.elapsed({id}).action) == Rejected::stale);
    auto first = write_job(root, opening);
    assert(first.publication == Publication::durable);
    assert(write_job(root, opening).publication == Publication::absent);
    assert(std::get<Rejected>(owner.stored({id, 2, Publication::durable}).action) ==
           Rejected::stale);
    auto launch = std::get<Launch>(owner.stored(first).action);
    assert(launch.wait_ms == 1000 && launch.id == id);
    assert(std::get<Rejected>(owner.stored(first).action) == Rejected::stale);
    Completed finished{id,
                       failure ? pkg::Outcome{pkg::Failure{"dependency missing"}}
                               : pkg::Outcome{Json{{"activation", "installed_inactive"}}},
                       2.0};
    assert(std::get<Rejected>(owner.completed({"foreign", Json::object(), 2.0}).action) ==
           Rejected::stale);
    Step save{Pending{}};
    if (timing) {
        auto handoff = std::get<Write>(owner.elapsed({id}).action);
        if (timing == 2)
            assert(std::holds_alternative<Pending>(owner.completed(finished).action));
        auto reply = owner.stored(write_job(root, handoff));
        assert(reply.handle && reply.handle->at("status") == "running" &&
               reply.handle->at("notification") == (bound ? "scheduled" : "unavailable"));
        auto running = std::get<Json>(pkg::inspect(root, pkg::Jobs{id}, id));
        assert(running["jobs"][0] == *reply.handle);
        lease::access::make_rw(save).assign(timing == 2 ? transfer::move(reply)
                                                        : owner.completed(finished));
    } else
        lease::access::make_rw(save).assign(owner.completed(finished));
    assert(std::get<Rejected>(owner.elapsed({id}).action) == Rejected::stale);
    assert(std::get<Rejected>(owner.completed(finished).action) == Rejected::stale);
    auto write = std::get<Write>(save.action);
    auto status = owner.stored(write_job(root, write));
    assert(write_job(root, write).publication == Publication::absent);
    if (bound && timing) {
        auto notify = std::get<Notify>(status.action);
        assert(notify.record["notification"] == "pending");
        Delivery ack{id, {}};
        if (notify_error)
            ack.error.emplace(pkg::Failure{"channel unavailable"});
        auto update = std::get<Write>(owner.delivered(ack).action);
        assert(std::get<Rejected>(owner.delivered(ack).action) == Rejected::stale);
        lease::access::make_rw(status).assign(owner.stored(write_job(root, update)));
    }
    assert(!owner.active());
    auto terminal = std::get<Closed>(status.action).record;
    assert(terminal["status"] == (failure ? "failed" : "ready"));
    assert(terminal["notification"] == (!timing        ? "not_needed"
                                        : !bound       ? "unavailable"
                                        : notify_error ? "failed"
                                                       : "queued"));
    assert(terminal.contains("notification_error") == bool(timing && bound && notify_error));
    assert(!terminal.contains("next_step"));
    auto disk = std::get<Json>(pkg::inspect(root, pkg::Jobs{id}));
    assert(disk["jobs"][0] == terminal);
    std::cout << terminal.dump() << '\n';
}
namespace rt = pal::native_v1::bootstrap::package_runtime;

namespace pc = pal::native_v1::bootstrap::package_completion;
namespace flow = bootstrap::package_publication;
struct ActivationHarness {
    std::string root, mode;
    uv_thread_t thread = uv_thread_self();
    uv_loop_t loop{};
    lane::WorkQueue queue{&loop};
    std::stop_source stop{};
    std::optional<pkg::Preparation> result{};
    std::vector<std::string> events{};
    flow::ChangedDone duplicate{};
    unsigned reports{};
    void gated() const {
        auto current = uv_thread_self();
        assert(uv_thread_equal(&current, &thread));
        assert(std::holds_alternative<pkg::InstallBusy>(publication::acquire(root, {})));
    }
    Enqueue change(flow::Change req, flow::ChangedDone done) {
        gated();
        using S = publication::Effect;
        auto target = root +
                      (req.identity.kind == pkg::Kind::provider ? "/channel/providers/"
                                                                : "/plugins/community/") +
                      req.identity.id;
        if (req.ticket.effect == S::Withdraw) {
            events.push_back("withdraw");
            lease::access::make_rw(duplicate).assign(done);
            if (mode == "stop")
                stop.request_stop();
            if (mode == "refuse")
                return Enqueue::full;
            done(publication::Membership{fs::exists(target), mode == "active"});
        } else if (req.ticket.effect == S::Activate) {
            events.push_back("activate");
            assert(fs::exists(target + "/.pal-package.json"));
            duplicate(publication::Membership{});
            if (mode == "late")
                stop.request_stop();
            if (mode == "record") {
                auto record = root + "/packages/records/plugin-demo.json";
                std::error_code ec;
                fs::rename(record, record + ".prior", ec);
                assert(!ec && fs::create_directory(record, ec));
            }
            if (mode == "failure" || mode == "cleanup" || mode == "restore")
                done(pkg::Failure{"attach failed", EIO});
            else
                done(req.prior.attach_after_scan(mode != "disabled")
                         ? publication::Activation::attached
                         : publication::Activation::installed_inactive);
        } else if (req.ticket.effect == S::Cleanup) {
            events.push_back("cleanup");
            assert(fs::exists(target + "/.pal-package.json"));
            if (mode == "cleanup")
                done(pkg::Failure{"cleanup failed", EBUSY});
            else
                done(publication::Success{});
        } else {
            assert(req.ticket.effect == S::Restore);
            events.push_back("restore");
            assert(fs::exists(target) == req.prior.existed);
            if (mode == "restore")
                done(pkg::Failure{"restore failed", EINVAL});
            else
                done(publication::Success{});
        }
        return Enqueue::queued;
    }
    LoopCommands<ActivationHarness> callbacks{lease::access::make_rw(*this)};
    void release(std::string job) {
        gated();
        assert(job == std::string(32, 'c'));
        events.push_back("release");
    }
    void report(pkg::Failure error) {
        assert(error.system == ESTALE);
        ++reports;
    }
    void finish(pkg::Preparation reply) {
        assert(!result);
        assert(std::holds_alternative<publication::Fence>(publication::acquire(root, {})));
        result.emplace(transfer::move(reply));
    }
    flow::Ports ports() {
        auto env = callbacks.port();
        return {
            [queue = queue.port()](auto slot, auto work, auto done) {
                return flow::submit(queue, transfer::move(slot), transfer::move(work),
                                    transfer::move(done));
            },
            [env](auto request, auto done) {
                return env->call<&ActivationHarness::change>(transfer::move(request),
                                                             transfer::move(done));
            },
            [env](std::string job) { env->call<&ActivationHarness::release>(transfer::move(job)); },
            [env](pkg::Failure error) {
                env->call<&ActivationHarness::report>(transfer::move(error));
            }};
    }
    auto completion() const {
        return [env = callbacks.port()](pkg::Preparation receipt) {
            env->call<&ActivationHarness::finish>(transfer::move(receipt));
        };
    }
};
static void publish_test(std::string root, pkg::Distribution host, std::string archive,
                         std::string mode) {
    ActivationHarness h{root, mode};
    assert(!uv_loop_init(&h.loop));
    flow::Flow service(h.ports());
    pkg::job::Operation op =
        archive == "plugin" || archive == "provider"
            ? pkg::job::Operation{Prepare{"demo", archive == "plugin" ? pkg::Kind::plugin
                                                                      : pkg::Kind::provider}}
            : pkg::job::Operation{Install{archive}};
    flow::Open open{root, host, {std::string(32, 'c'), op, 100}};
    auto finish = h.completion();
    assert(service.start(open, h.stop.get_token(), finish) == Enqueue::queued);
    assert(service.start(open, {}, finish) == Enqueue::full);
    assert(!h.result && service.busy());
    assert(!uv_run(&h.loop, UV_RUN_DEFAULT));
    assert(!service.busy() && h.result && !uv_loop_close(&h.loop));
    assert(h.reports == std::count(h.events.begin(), h.events.end(), "activate"));
    Json reply = {{"events", h.events}};
    if (auto* error = std::get_if<pkg::Failure>(&*h.result))
        wire_json::put(&reply, "error", error->diagnostic);
    else
        wire_json::put(&reply, "record", std::get<Json>(std::exchange(h.result, {}).value()));
    std::cout << reply.dump() << '\n';
}
struct Harness {
    explicit Harness(std::string path) : root(transfer::move(path)) {}
    std::string root;
    uv_loop_t loop{};
    lane::WorkQueue queue{&loop};
    std::map<std::uint64_t, ReceiptSink<TimerReceipt>> timers;
    std::uint64_t next{};
    std::vector<pkg::Outcome> replies;
    std::vector<pkg::Failure> failures;
    std::vector<Json> notices;
    lane::PrepareDone complete;
    std::optional<rt::Service> service;
    std::optional<bootstrap::ToolCallOutcome> status;
    std::string id;
    int starts{}, stops{}, wakes{};
    bool refuse_retry{};
    void fire(std::uint64_t timer, TimerDisposition reason) {
        auto handle = timers.extract(timer);
        assert(!handle.empty() && handle.mapped()({timer, reason}) == ReceiptDelivery::delivered);
    }
    void drain() {
        assert(uv_run(&loop, UV_RUN_DEFAULT) == 0);
    }
    LoopCommands<Harness> callbacks{lease::access::make_rw(*this)};
    template <auto Method> auto bind() const {
        return [port = callbacks.port()](auto... values) {
            return port->template call<Method>(transfer::move(values)...);
        };
    }
    CacheTimerAdmission schedule(std::uint64_t ms, ReceiptSink<TimerReceipt> callback) {
        assert(ms > 0 && ms <= 5000);
        if (ms == 100 && refuse_retry)
            return {Enqueue::full, 0};
        auto timer = ++next;
        timers.emplace(timer, transfer::move(callback));
        return {Enqueue::queued, timer};
    }
    bool cancel(std::uint64_t timer) const {
        return timers.contains(timer);
    }
    void report(pkg::Failure failure) {
        failures.push_back(transfer::move(failure));
    }
    void receive(pkg::Outcome value) {
        replies.push_back(transfer::move(value));
    }
    void wake() {
        ++wakes;
    }
    void stop() {
        ++stops;
    }
    void inspect(bootstrap::package_observation::Query query, rt::Done done) {
        service->inspect(std::exchange(query.jobs, {}), query.wait, transfer::move(done));
    }
    void published(pc::Stamp stamp, std::string scope) {
        service->delivered(transfer::move(stamp), transfer::move(scope));
    }
    void status_ready(bootstrap::ToolCallOutcome result) {
        assert(!status);
        status.emplace(transfer::move(result));
    }
    bootstrap::ToolCallResult read_status(bootstrap::NativeToolStart start, Json args) {
        assert(!status);
        bootstrap::ToolCallRequest call;
        call.tool_name.assign("inspect_package_status");
        call.call_id.assign("call-status");
        call.turn_id.assign("query-turn");
        wire_json::replace(&call.arguments, transfer::move(args));
        start(transfer::move(call), bind<&Harness::status_ready>());
        drain();
        auto outcome = std::exchange(status, {});
        assert(outcome && std::holds_alternative<bootstrap::ToolCallResult>(*outcome));
        return std::get<bootstrap::ToolCallResult>(transfer::move(outcome).value());
    }
    Enqueue remember(lane::PrepareDone done) {
        ++starts;
        lease::access::make_rw(complete).assign(transfer::move(done));
        return Enqueue::queued;
    }
    Enqueue execute(Launch launch, lane::PrepareDone done) {
        id.assign(launch.id);
        return remember(transfer::move(done));
    }
    void started() {
        ++starts;
    }
    std::optional<pkg::Failure> notify(Notify notice) {
        notices.push_back(transfer::move(notice).record);
        return {};
    }
    rt::Ports ports() {
        return {[queue = queue.port(), directory = root](auto port, auto query, auto active,
                                                         auto done) {
                    return lane::submit_read(queue, transfer::move(port), directory,
                                             transfer::move(query), transfer::move(active),
                                             transfer::move(done));
                },
                [queue = queue.port(), directory = root](auto port, auto write, auto done) {
                    return lane::submit_write(queue, transfer::move(port), directory,
                                              transfer::move(write), transfer::move(done));
                },
                bind<&Harness::schedule>(),
                bind<&Harness::cancel>(),
                bind<&Harness::report>(),
                {}};
    }
};
static Json contention_test(std::string root, pkg::Distribution dist, std::string name) {
    Harness h{transfer::move(root)};
    assert(uv_loop_init(&h.loop) == 0);
    h.service.emplace(h.ports());
    auto receive = h.bind<&Harness::receive>();
    auto prepare = [start = h.bind<&Harness::started>(), queue = h.queue.port(), directory = h.root,
                    dist](auto port, Prepare op, std::stop_token stop, lane::PrepareDone done) {
        start();
        return lane::submit_prepare(queue, transfer::move(port),
                                    {directory, transfer::move(op), dist, stop},
                                    transfer::move(done));
    };
    auto notify = h.service->notifier({"opening", {"local", "socket", "{}", "scope", {}}},
                                      h.bind<&Harness::wake>());
    assert(notify);
    std::error_code ec;
    fs::create_directories(h.root + "/packages", ec);
    assert(!ec);
    int lock = posix::open_file((h.root + "/packages/.install.lock").c_str(),
                                O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    assert(lock >= 0 && !::flock(lock, LOCK_EX | LOCK_NB));
    Prepare op{name, pkg::Kind::builtin};
    assert(h.service->prepare(op, 25, prepare, notify, receive) == Enqueue::queued);
    h.drain();
    assert(h.starts == 1 && h.timers.size() == 2 && h.replies.empty());
    h.fire(1, TimerDisposition::due);
    h.drain();
    auto handle = std::get<Json>(h.replies.at(0));
    assert(handle["status"] == "running" && handle["notification"] == "scheduled");
    h.service->inspect({handle["job_id"].get<std::string>()}, 5000, receive);
    assert(h.service->prepare(op, 25, prepare, notify, receive) == Enqueue::full);
    h.fire(2, TimerDisposition::due);
    h.drain();
    assert(h.starts == 2 && h.replies.size() == 1 && h.timers.size() == 2);
    assert(!::flock(lock, LOCK_UN));
    h.fire(4, TimerDisposition::due);
    h.drain();
    assert(h.starts == 3 && h.replies.size() == 2 && h.wakes == 1);
    auto terminal = std::get<Json>(h.replies.at(1))["jobs"].at(0);
    assert(terminal["job_id"] == handle["job_id"] && terminal["status"] == "ready" &&
           terminal["notification"] == "queued");
    auto stamp = h.service->next_notice();
    assert(stamp && stamp->job == terminal["job_id"].get<std::string>());
    namespace b = pal::native_v1::bootstrap;
    auto status_tool = b::package_observation::declaration(h.bind<&Harness::inspect>(),
                                                           h.bind<&Harness::published>());
    auto start = std::get<b::NativeToolStart>(status_tool.handler);
    auto all = h.read_status(start, Json::object());
    assert(all.result.value.ok && !all.full_publication);
    auto exact = h.read_status(start, {{"job_id", stamp->job}});
    assert(exact.publishes_full_result() && h.service->next_notice() == stamp);
    exact.full_publication("other");
    assert(h.service->next_notice() == stamp);
    exact.result.value.content.assign("preview");
    assert(!exact.publishes_full_result());
    auto observed = h.service->claim_notice(*stamp);
    assert(observed && observed->origin.turn == "opening" &&
           observed->origin.route.scope == "scope" && !h.service->claim_notice(*stamp));
    assert(std::get<ir::Text>(observed->message.parts.at(0)).text.find(name) != std::string::npos);
    h.fire(3, TimerDisposition::cancelled);
    assert(!h.service->busy());
    // Even with the same errno as contention, a hook failure after the
    // lock was acquired must never be replayed.
    auto after_start = [remember = h.bind<&Harness::remember>()](auto, Prepare, std::stop_token,
                                                                 lane::PrepareDone done) {
        return remember(transfer::move(done));
    };
    assert(h.service->prepare(op, 1000, after_start, {}, receive) == Enqueue::queued);
    h.drain();
    auto first = h.complete;
    first(pkg::InstallBusy{});
    h.fire(6, TimerDisposition::due);
    first(Json::object());
    assert(h.failures.size() == 1 && h.starts == 5);
    h.complete(pkg::Failure{"hook already started", EWOULDBLOCK});
    h.drain();
    assert(std::get<Json>(h.replies.at(2))["system"] == EWOULDBLOCK && h.timers.size() == 1);
    h.fire(5, TimerDisposition::cancelled);
    lease::access::make_rw(h.complete).assign(lane::PrepareDone{});
    assert(!h.service->busy());
    assert(!::flock(lock, LOCK_EX | LOCK_NB));
    h.refuse_retry = true;
    assert(h.service->prepare(op, 500, prepare, {}, receive) == Enqueue::queued);
    h.drain();
    assert(std::get<Json>(h.replies.at(3))["error"] == "package lock retry unavailable");
    h.fire(7, TimerDisposition::cancelled);
    h.refuse_retry = false;
    assert(!h.service->busy());
    assert(h.service->prepare(op, 500, prepare, {}, receive) == Enqueue::queued);
    h.drain();
    assert(h.starts == 7 && h.timers.size() == 2);
    h.service->stop();
    h.drain();
    assert(h.service->busy() && std::get<Json>(h.replies.at(4))["system"] == ECANCELED);
    h.fire(9, TimerDisposition::due);
    assert(h.service->busy() && h.starts == 7);
    h.fire(8, TimerDisposition::cancelled);
    assert(!h.service->busy() && h.wakes == 1 && h.timers.empty());
    h.service.reset();
    assert(!::close(lock) && !uv_loop_close(&h.loop));
    return terminal;
}
static void runtime_test(std::string root) {
    Harness h{transfer::move(root)};
    assert(uv_loop_init(&h.loop) == 0);
    rt::Service service(h.ports());
    rt::Request request{Prepare{"sample", pkg::Kind::builtin}, 100, h.bind<&Harness::execute>(),
                        h.bind<&Harness::notify>(), h.bind<&Harness::stop>()};
    auto receive = h.bind<&Harness::receive>();
    assert(service.start(request, receive) == Enqueue::queued);
    assert(service.start(request, receive) == Enqueue::full);
    h.drain();
    assert(h.starts == 1 && h.timers.size() == 1 && h.replies.empty());
    h.fire(1, TimerDisposition::due);
    h.drain();
    assert(std::get<Json>(h.replies.at(0))["notification"] == "scheduled");
    service.inspect({h.id}, 10, receive);
    service.inspect({h.id}, 5000, receive);
    service.inspect({h.id}, 5000, receive);
    h.fire(2, TimerDisposition::due);
    h.drain();
    assert(std::get<Json>(h.replies.at(1))["jobs"][0]["status"] == "running");
    h.complete(Json{{"ok", true}});
    h.drain();
    assert(h.replies.size() == 4 && service.busy() && h.notices.size() == 1);
    assert(h.notices.front()["notification"] == "pending");
    for (std::size_t n : {2u, 3u})
        assert(std::get<Json>(h.replies[n])["jobs"][0]["notification"] == "queued");
    auto stale = h.complete;
    assert(service.start(request, receive) == Enqueue::queued);
    h.drain();
    h.fire(3, TimerDisposition::cancelled);
    h.fire(4, TimerDisposition::cancelled);
    stale(Json::object());
    assert(service.busy() && h.failures.size() == 1);
    h.complete(pkg::Failure{"dependency missing"});
    h.drain();
    assert(std::get<Json>(h.replies.at(4))["status"] == "failed" && h.notices.size() == 1);
    assert(service.busy());
    h.fire(5, TimerDisposition::cancelled);
    assert(!service.busy());
    request.wait_ms = 0;
    lease::access::make_rw(request.notify).assign(rt::Notify{});
    assert(service.start(request, receive) == Enqueue::queued);
    h.drain();
    assert(std::get<Json>(h.replies.at(5))["notification"] == "unavailable");
    service.stop();
    service.stop();
    assert(service.busy() && h.stops == 1 && service.start(request, receive) == Enqueue::closed);
    h.complete(pkg::Failure{"stopped"});
    h.drain();
    assert(!service.busy() && h.notices.size() == 1 && h.replies.size() == 6 && h.starts == 3);
    lease::access::make_rw(h.complete).assign(lane::PrepareDone{});
    assert(uv_loop_close(&h.loop) == 0);
}
static void prepare_test(std::string root) {
    using K = pkg::Kind;
    pkg::DistributionRoot distribution{root + "/distribution"};
    std::error_code ec;
    assert(fs::create_directories(distribution.path + "/skill", ec) && !ec);
    auto manifest = distribution.path + "/skill/plugin.toml";
    assert(::symlink("/dev/null", manifest.c_str()) == 0);
    assert(std::get<pkg::Failure>(pkg::distribution_manifest(distribution, "skill")).system ==
           ELOOP);
    assert(::unlink(manifest.c_str()) == 0);
    for (auto bytes : {"[broken", "plugin_id='wrong'\nversion='1'",
                       "plugin_id='skill'\nversion='1'\ninstallation=3"}) {
        std::ofstream(manifest) << bytes;
        assert(std::holds_alternative<pkg::Failure>(
            pkg::distribution_manifest(distribution, "skill")));
    }
    std::ofstream(manifest) << "plugin_id='skill'\nversion='1.0.0'";
    struct Attempts final {
        unsigned resolutions{};
        std::vector<std::string> stages;
        std::stop_source stop;
        LoopCommands<Attempts> commands{lease::access::make_rw(*this)};
        void resolved() {
            ++resolutions;
        }
        void record(std::string stage) {
            stages.push_back(transfer::move(stage));
        }
        void cancel() {
            stop.request_stop();
        }
        auto lookup(pkg::DistributionRoot source) {
            return [port = commands.port(), source](std::string name) {
                port->call<&Attempts::resolved>();
                assert(name == "skill");
                return pkg::distribution_manifest(source, transfer::move(name));
            };
        }
        auto record_stage() {
            return [port = commands.port()](std::string stage) {
                port->call<&Attempts::record>(transfer::move(stage));
            };
        }
        auto cancel_hook() {
            return [port = commands.port()](pkg::HookRequest) {
                port->call<&Attempts::cancel>();
                return Json{{"ok", true}};
            };
        }
    } attempts;
    pkg::PreparePorts ports{attempts.lookup(distribution), {}, {}};
    auto run = [root](K kind, pkg::PreparePorts bindings) {
        return pkg::prepare(root, {"skill", kind}, transfer::move(bindings));
    };
    auto record = [root]() {
        auto result = pkg::inspect(root, pkg::Record{K::builtin, "skill"});
        return std::get<Json>(result)["items"].at(0);
    };
    assert(
        std::holds_alternative<pkg::Failure>(pkg::prepare(root, {"../skill", K::builtin}, ports)));
    assert(std::get<pkg::Failure>(run(K::provider, ports)).system == ENOENT &&
           !attempts.resolutions);
    auto initial = std::get<Json>(run(K::plugin, ports));
    assert(record() == initial && attempts.resolutions == 1);
    auto path = root + "/packages/records/plugin-skill.json";
    for (auto bytes : {"bad", R"({"status":"uninstalling"})", R"({"status":"cleanup_failed"})",
                       R"({"status":"uninstalled"})", "{}"}) {
        std::ofstream(path) << bytes;
        assert(std::holds_alternative<pkg::Failure>(run(K::plugin, ports)) &&
               attempts.resolutions == 1);
    }
    assert(::unlink(path.c_str()) == 0 && ::symlink("absent", path.c_str()) == 0);
    assert(std::get<pkg::Failure>(run(K::plugin, ports)).system == ELOOP &&
           attempts.resolutions == 1);
    assert(::unlink(path.c_str()) == 0);
    std::ofstream(path) << R"({"artifact":"/cached","sha256":"abc"})";
    auto reinstall = [](pkg::CachedArtifact artifact) {
        assert(artifact.target.id == "skill" && artifact.target.kind == K::plugin &&
               artifact.path == "/cached" && artifact.sha256 == "abc");
        return Json{{"cached", true}};
    };
    assert(std::get<Json>(run(K::plugin, {ports.builtin, {}, reinstall}))["cached"] == true &&
           attempts.resolutions == 1);
    auto wrong = [](std::string) { return pkg::BuiltinManifest{"2", "hooks", "wrong"}; };
    assert(std::holds_alternative<pkg::Failure>(run(K::builtin, {wrong, {}, {}})) &&
           record() == initial);
    auto builtin = [](std::string) { return pkg::BuiltinManifest{"2", "hooks", "pal.install.v1"}; };
    auto failing = [root, record, builtin, run,
                    stage = attempts.record_stage()](pkg::HookRequest request) -> pkg::Outcome {
        assert(request.module == "hooks" && request.root == root);
        auto current = record();
        assert(current["stage"] == request.stage && current["status"] == "running");
        assert(std::holds_alternative<pkg::InstallBusy>(run(K::builtin, {builtin, {}, {}})));
        stage(request.stage);
        if (request.stage == "prepare")
            return pkg::Failure{"dependency missing", ENOENT};
        return Json{{"ok", true}};
    };
    assert(std::get<pkg::Failure>(run(K::builtin, {builtin, failing, {}})).system == ENOENT);
    assert((attempts.stages == std::vector<std::string>{"check", "prepare"}));
    auto failed = record();
    assert(failed["status"] == "failed" && failed["stage"] == "prepare" &&
           failed["error"] == "dependency missing" && failed["check_result"]["ok"] == true);
    assert(std::get<pkg::Failure>(pkg::prepare(root, {"skill", K::builtin},
                                               {builtin, attempts.cancel_hook(), {}},
                                               attempts.stop.get_token()))
               .system == ECANCELED);
    assert(record()["status"] == "failed");
    auto invalid = [](pkg::HookRequest) { return Json{{"ok", 1}}; };
    assert(std::holds_alternative<pkg::Failure>(run(K::builtin, {builtin, invalid, {}})) &&
           record()["status"] == "failed");
    auto busy = [](pkg::HookRequest) { return pkg::Failure{"hook already started", EWOULDBLOCK}; };
    assert(std::get<pkg::Failure>(run(K::builtin, {builtin, busy, {}})).system == EWOULDBLOCK &&
           record()["status"] == "failed");
    auto refused = [](pkg::HookRequest) { return Json{{"ok", false}, {"error", "not ready"}}; };
    assert(std::get<pkg::Failure>(run(K::builtin, {builtin, refused, {}}))
               .diagnostic.find("not ready") != std::string::npos);
    auto large = [](pkg::HookRequest) {
        return Json{{"ok", true}, {"payload", std::string(1024 * 1024, 'z')}};
    };
    assert(std::get<pkg::Failure>(run(K::builtin, {builtin, large, {}})).system == EFBIG &&
           record()["status"] == "failed");
    auto success = [](pkg::HookRequest request) {
        return Json{{"ok", true}, {"called", request.stage}};
    };
    auto ready = std::get<Json>(run(K::builtin, {builtin, success, {}}));
    assert(ready == record() && ready["verify_result"]["called"] == "verify" &&
           ready["status"] == "ready" && !ready.contains("error"));
}
struct HookHarness {
    uv_timer_t tick{};
    uv_loop_t loop{};
    lane::WorkQueue queue{&loop};
    uv_thread_t thread = uv_thread_self();
    std::string marker;
    std::stop_source stop;
    unsigned ticks{};
    std::optional<pkg::Preparation> result{};
    LoopCommands<HookHarness> callbacks{lease::access::make_rw(*this)};
    auto sink() {
        return [env = callbacks.port()](pkg::Preparation result) {
            env->call<&HookHarness::complete>(transfer::move(result));
        };
    }
    void complete(pkg::Preparation receipt) {
        auto current = uv_thread_self();
        assert(uv_thread_equal(&current, &thread) && !result);
        result.emplace(transfer::move(receipt));
        uv_close(interop::uv_handle(&tick), nullptr);
    }
    static void heartbeat(uv_timer_t* timer) {
        auto* self = static_cast<HookHarness*>(timer->data);
        ++self->ticks;
        if (!self->marker.empty() && ::access(self->marker.c_str(), F_OK) == 0)
            self->stop.request_stop();
    }
};
static void hooked(std::string root, pkg::Distribution dist, std::string name, bool cancel) {
    HookHarness h;
    if (cancel)
        h.marker.assign(root + "/started");
    assert(!uv_loop_init(&h.loop) && !uv_timer_init(&h.loop, &h.tick));
    uv_handle_set_data(interop::uv_handle(&h.tick), &h);
    assert(!uv_timer_start(&h.tick, HookHarness::heartbeat, 1, 5));
    lane::PrepareSlot slot;
    auto port = slot.port();
    auto done = h.sink();
    lane::PrepareWork work{
        root, {name, pkg::Kind::builtin}, transfer::move(dist), h.stop.get_token()};
    assert(lane::submit_prepare(h.queue.port(), port, work, done) ==
           pal::native_v1::Enqueue::queued);
    assert(lane::submit_prepare(h.queue.port(), port, transfer::move(work), done) ==
           pal::native_v1::Enqueue::full);
    assert(!uv_run(&h.loop, UV_RUN_DEFAULT) && h.result && !slot.busy() && !uv_loop_close(&h.loop));
    auto status = std::get<Json>(pkg::inspect(root, pkg::Record{pkg::Kind::builtin, name}));
    Json result = {{"ticks", h.ticks}, {"items", status["items"]}};
    if (auto* failure = std::get_if<pkg::Failure>(&*h.result)) {
        wire_json::put(&result, "error", failure->diagnostic);
        wire_json::put(&result, "system", failure->system);
    } else {
        auto receipt = std::get<Json>(*h.result);
        assert(status["items"].at(0) == receipt);
        wire_json::put(&result, "record", receipt);
    }
    std::cout << result.dump() << '\n';
}
static Json notice_test() {
    std::string id(32, 'a');
    Json record = {{"status", "ready"},
                   {"started_at", 2.5},
                   {"finished_at", 4.75},
                   {"operation", "install"},
                   {"job_id", id},
                   {"result", {{"id", "demo"}, {"activation", "installed_inactive"}}},
                   {"notification", "pending"},
                   {"notification_error", "private"},
                   {"next_step", "private"}};
    pc::Origin origin{"original", {"local", "fixture", R"({"chat_id":123})", "scope", {}}};
    Json one{{"jobs", Json::array({record})}};
    Json two{{"jobs", Json::array({record, record})}};
    auto stamp = pc::status_stamp(id, &one);
    assert(stamp && !pc::status_stamp(std::string(32, 'b'), &one));
    assert(!pc::status_stamp(id, &two));
    pc::Queue queue;
    queue.delivered(*stamp, "scope", true);
    assert(!queue.enqueue({id, record}, origin) && !queue.next());
    queue.producer_finished();
    assert(!queue.enqueue({id, record}, origin) && queue.next() == stamp);
    queue.delivered({id, 5.0}, "scope", false);
    queue.delivered(*stamp, "other", false);
    assert(queue.next() == stamp);
    queue.delivered(*stamp, "scope", false);
    assert(!queue.next());
    assert(!queue.enqueue({id, record}, origin));
    auto observed = queue.claim(*stamp);
    assert(observed && !queue.next() && observed->message.metadata.empty() &&
           observed->message.role == ir::Role::user);
    auto text = std::get<ir::Text>(observed->message.parts.at(0)).text;
    assert(text.find("private") == text.npos && text.find("chat_id") == text.npos &&
           text.find("original") == text.npos);
    wire_json::put(&record["result"], "api_key", "not-visible");
    wire_json::put(&record["result"], "traceback", "not-visible");
    assert(!queue.enqueue({id, record}, origin));
    auto safe = queue.claim(*stamp);
    assert(safe && std::get<ir::Text>(safe->message.parts.at(0)).text.find("not-visible") ==
                       std::string::npos);
    return {{"id", observed->message.message_id},
            {"text", text},
            {"kind", observed->message.semantic_kind},
            {"origin", observed->origin.turn}};
}
int main(int argc, char** argv) {
    if (argc == 7 && std::string_view(argv[1]) == "publish") {
        publish_test(argv[2], {argv[3], argv[4]}, argv[5], argv[6]);
        return 0;
    }
    if (argc == 6 && std::string_view(argv[1]) == "candidate") {
        auto archive = pkg::artifact::admit(argv[2], argv[5]);
        Json receipt;
        if (auto* error = std::get_if<pkg::Failure>(&archive))
            wire_json::replace(&receipt, {{"error", error->diagnostic}, {"system", error->system}});
        else {
            auto value =
                pkg::prepare_candidate({argv[3], argv[4]}, argv[2],
                                       std::get<pkg::artifact::Snapshot>(transfer::move(archive)));
            if (auto* error = std::get_if<pkg::Failure>(&value))
                wire_json::replace(&receipt,
                                   {{"error", error->diagnostic}, {"system", error->system}});
            else {
                auto candidate = std::get<pkg::Candidate>(transfer::move(value));
                assert(!candidate.host.empty());
                wire_json::replace(&receipt, transfer::move(candidate).record);
            }
        }
        std::cout << receipt.dump() << '\n';
        return 0;
    }
    if ((argc == 4 && std::string_view(argv[1]) == "admit") ||
        (argc == 3 && std::string_view(argv[1]) == "archive") ||
        (argc == 7 && std::string_view(argv[1]) == "cache")) {
        auto result = argc == 4   ? pkg::artifact::admit(argv[2], argv[3])
                      : argc == 3 ? pkg::artifact::archive_file(argv[2])
                                  : pkg::artifact::cached({{std::string_view(argv[3]) == "plugin"
                                                                ? pkg::Kind::plugin
                                                                : pkg::Kind::provider,
                                                            argv[4]},
                                                           argv[2],
                                                           argv[5],
                                                           argv[6],
                                                           {}});
        Json record;
        if (auto* failure = std::get_if<pkg::Failure>(&result))
            wire_json::replace(&record,
                               {{"error", failure->diagnostic}, {"system", failure->system}});
        else {
            auto snapshot = std::get<pkg::artifact::Snapshot>(transfer::move(result));
            wire_json::replace(
                &record,
                {{"id", snapshot.target.id},
                 {"kind", snapshot.target.kind == pkg::Kind::plugin ? "plugin" : "provider"},
                 {"version", snapshot.version},
                 {"sha256", snapshot.sha256},
                 {"entries", snapshot.files.size()},
                 {"wheel", snapshot.wheel.value_or("")},
                 {"hooks", snapshot.hooks.value_or("")}});
        }
        std::cout << record.dump() << '\n';
        return 0;
    }
    auto observation = notice_test();
    if (argc == 2 && std::string_view(argv[1]) == "notice") {
        std::cout << observation.dump() << '\n';
        return 0;
    }
    if (argc == 6 && std::string_view(argv[1]) == "contention") {
        auto result = contention_test(argv[2], {argv[3], argv[4]}, argv[5]);
        std::cout << result.dump() << '\n';
        return 0;
    }
    if (argc == 7 && std::string_view(argv[1]) == "hook") {
        std::string_view mode = argv[6];
        hooked(argv[2], {argv[3], argv[4], mode == "timeout" ? 500u : 10000u}, argv[5],
               mode == "cancel");
        return 0;
    }
    char path[] = "/tmp/pal-pkg-XXXXXX";
    auto* directory = mkdtemp(path);
    assert(directory);
    std::string root = directory;
    if (argc == 3 && std::string_view(argv[1]) == "prepare") {
        pkg::PreparePorts ports{[source = pkg::DistributionRoot{argv[2]}](std::string name) {
                                    return pkg::distribution_manifest(source, transfer::move(name));
                                },
                                {},
                                {}};
        auto hook = std::get<pkg::BuiltinManifest>(ports.builtin("sqlite_vec_l3"));
        assert(hook.protocol == "pal.install.v1" &&
               hook.module == "pal.plugins_builtin.sqlite_vec_l3.installation");
        auto prepared = std::get<Json>(pkg::prepare(root, {"skill", pkg::Kind::plugin}, ports));
        assert(prepared ==
               std::get<Json>(pkg::inspect(root, pkg::Record{pkg::Kind::builtin, "skill"}))["items"]
                   .at(0));
        std::cout << prepared.dump() << '\n';
        std::error_code ec;
        fs::remove_all(root, ec);
        assert(!ec);
        return 0;
    }
    switch_test();
    removal_test();
    for (bool plugin : {false, true})
        for (bool prior : {false, true})
            files_test(root + "/files" + std::to_string(plugin) + std::to_string(prior), plugin,
                       prior);
    prepare_test(root);
    runtime_test(root);
    auto fixture = root + "/fixture";
    std::error_code fixture_error;
    assert(fs::create_directories(fixture + "/pal/plugins_builtin/sample", fixture_error));
    std::ofstream(fixture + "/pal/plugins_builtin/sample/plugin.toml")
        << "plugin_id='sample'\nversion='1'";
    contention_test(root + "/contention", {"/fixture/python", fixture}, "sample");
    unsigned serial = 0;
    for (int timing : {0, 1, 2})
        for (bool fail : {false, true})
            for (bool bound : {false, true})
                for (bool notice : {false, true}) {
                    if (notice && (!timing || !bound))
                        continue;
                    char hex[32];
                    auto written = std::to_chars(std::begin(hex), std::end(hex), ++serial, 16);
                    assert(written.ec == std::errc{});
                    std::string id(static_cast<std::size_t>(std::end(hex) - written.ptr), '0');
                    id.append(hex, written.ptr);
                    check(root, id, fail, bound, notice, timing);
                }
    std::string id(32, 'b');
    Owner job;
    auto open = std::get<Write>(job.begin({id, Uninstall{"x", false}, 0, false, 0}).action);
    assert(std::holds_alternative<Launch>(job.stored(write_job(root, open)).action));
    auto handoff = std::get<Write>(job.elapsed({id}).action);
    auto miss =
        job.stored({id, handoff.revision, Publication::absent, pkg::Failure{"disk full", ENOSPC}});
    assert(!miss.handle && miss.storage_error && job.active());
    auto save = std::get<Write>(job.completed({id, Json::object(), 3.0}).action);
    auto file = root + "/packages/jobs/" + id + ".json";
    std::ofstream(file) << "{}";
    auto stale = job.stored(write_job(root, save));
    assert(stale.storage_error && stale.storage_error->system == ESTALE && !job.active() &&
           std::holds_alternative<Unconfirmed>(stale.action));
    assert(::unlink(file.c_str()) == 0 && ::symlink("/dev/null", file.c_str()) == 0);
    assert(write_job(root, save).publication == Publication::absent);
    Owner unavailable;
    auto refused = unavailable.stored(
        write_job(root, std::get<Write>(unavailable.begin({id, Install{"x"}, 0, true, 0}).action)));
    assert(std::holds_alternative<Unconfirmed>(refused.action) && refused.storage_error &&
           !unavailable.active());
    std::error_code ec;
    fs::remove_all(root, ec);
    assert(!ec);
}
