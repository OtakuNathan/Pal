// Independent verifier corpus for the native resident kernel.
//
// These cases are written against the frozen public headers only
// (pal_native/resident.hpp, pal_native/effects.hpp) and an independently written
// fake edge. They check the observable project definition: which typed mark is
// emitted, with which subject/status/round, in which order, and what the session
// reports at drain.

#include "pal_native/resident.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {

using namespace pal::native_v1;
using namespace std::chrono_literals;

using PreflightResult = Preflight::Result;
using AcceptResult = std::variant<Batch, Answer>;

// ---------------------------------------------------------------- static shape

// Exactly one typed terminal per admitted request, and the close terminal keeps
// both stages (never a generic fault alternative).
static_assert(std::is_same_v<Terminal<CloseTurn>, CloseReceipt>);
static_assert(std::is_same_v<Terminal<Open>, std::variant<Point, Fault>>);
static_assert(std::is_same_v<Terminal<OpenBackground>, std::variant<Point, Fault>>);
static_assert(std::is_same_v<Terminal<Invoke>, std::variant<RecordedResult, Fault>>);
static_assert(std::is_same_v<Terminal<Interject>, std::variant<Merged, Fault>>);
static_assert(std::is_same_v<Terminal<SealRound>, std::variant<Point, Fault>>);
static_assert(std::is_same_v<Terminal<Reply>, std::variant<Reply::Result, Fault>>);
static_assert(std::is_same_v<Terminal<PresentUpdate>, std::variant<UpdatePresented, Fault>>);
// One owned alternative per operation in the effect protocol.
static_assert(std::variant_size_v<Effect> == 12);
// The borrowed relationship is unique: a Resident is never copied or assigned.
static_assert(!std::is_copy_constructible_v<Resident>);
static_assert(!std::is_copy_assignable_v<Resident>);
static_assert(std::is_destructible_v<Resident>);
// Trace alternative for a refusal never carries a blocker as its subject.
static_assert(std::is_same_v<decltype(TraceEvent<Mark::admission_refused, std::monostate,
        AdmissionDenied>{}.subject), std::monostate>);

// ---------------------------------------------------------------- assertions

int failures = 0;

void note(bool ok, char const* expression, char const* file, int line) {
    if (ok) return;
    std::fprintf(stderr, "VERIFIER CHECK failed %s:%d: %s\n", file, line, expression);
    ++failures;
}

#define CHECK(expr) note((expr), #expr, __FILE__, __LINE__)

void fail_message(char const* what) {
    std::fprintf(stderr, "VERIFIER SETUP failed: %s\n", what);
    ++failures;
}

// ---------------------------------------------------------------- fake edge

struct Recorder final {
private:
  ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, Recorder> observer_slot_{this};
public:
  [[nodiscard]] auto bind_observer() { return observer_slot_.bind_observer(); }
    void observe(Trace trace) noexcept {
        std::lock_guard<std::mutex> lock{mu_};
        traces.push_back(trace);
    }

    std::vector<Trace> copy() const {
        std::lock_guard<std::mutex> lock{mu_};
        return traces;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock{mu_};
        return traces.size();
    }

private:
    mutable std::mutex mu_;
    std::vector<Trace> traces;
};

struct Port final {
private:
  ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, Port> effects_slot_{this};
public:
  [[nodiscard]] auto bind_effects() { return effects_slot_.bind_effects(); }
    Enqueue submit(Effect effect) noexcept {
        std::lock_guard<std::mutex> lock{mu_};
        Enqueue const one_shot = once.exchange(Enqueue::queued);
        if (one_shot != Enqueue::queued) return one_shot;
        Enqueue const sticky = always.load();
        if (sticky != Enqueue::queued) return sticky;
        queue.push_back(std::move(effect));
        cv_.notify_all();
        return Enqueue::queued;
    }

    void cancel_generation(Ticket ticket) noexcept {
        std::lock_guard<std::mutex> lock{mu_};
        cancelled.push_back(ticket);
    }

    std::optional<Effect> take(std::chrono::milliseconds timeout = 4000ms) {
        std::unique_lock<std::mutex> lock{mu_};
        if (!cv_.wait_for(lock, timeout, [this] { return !queue.empty(); })) return std::nullopt;
        Effect effect = std::move(queue.front());
        queue.pop_front();
        return effect;
    }

    std::size_t pending() const {
        std::lock_guard<std::mutex> lock{mu_};
        return queue.size();
    }

    std::vector<Ticket> cancelled_tickets() const {
        std::lock_guard<std::mutex> lock{mu_};
        return cancelled;
    }

    std::atomic<Enqueue> once{Enqueue::queued};  // one-shot enqueue answer
    std::atomic<Enqueue> always{Enqueue::queued}; // sticky enqueue answer

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Effect> queue;
    std::vector<Ticket> cancelled;
};

// ---------------------------------------------------------------- trace views

template<class Obs>
std::vector<Obs> collect(std::vector<Trace> const& traces) {
    std::vector<Obs> result;
    for (auto const& trace : traces) {
        if (auto const* event = std::get_if<Obs>(&trace.observation)) result.push_back(*event);
    }
    return result;
}

template<class Obs>
std::vector<std::pair<Obs, std::optional<std::uint64_t>>> collect_rounds(
    std::vector<Trace> const& traces) {
    std::vector<std::pair<Obs, std::optional<std::uint64_t>>> result;
    for (auto const& trace : traces) {
        if (auto const* event = std::get_if<Obs>(&trace.observation)) {
            result.emplace_back(*event, trace.round);
        }
    }
    return result;
}

std::size_t count_mark(std::vector<Trace> const& traces, Mark mark) {
    std::size_t total = 0;
    for (auto const& trace : traces) {
        total += std::visit([mark](auto const& event) {
            return std::decay_t<decltype(event)>::mark == mark ? 1u : 0u;
        }, trace.observation);
    }
    return total;
}

std::vector<Mark> marks_of(std::vector<Trace> const& traces) {
    std::vector<Mark> result;
    for (auto const& trace : traces) {
        result.push_back(std::visit(
            [](auto const& event) { return std::decay_t<decltype(event)>::mark; },
            trace.observation));
    }
    return result;
}

std::size_t index_of(std::vector<Mark> const& marks, Mark mark) {
    for (std::size_t index = 0; index < marks.size(); ++index) {
        if (marks[index] == mark) return index;
    }
    return marks.size();
}

std::size_t count_mark(std::vector<Mark> const& marks, Mark mark) {
    return static_cast<std::size_t>(std::count(marks.begin(), marks.end(), mark));
}

using Submitted = TraceEvent<Mark::effect_submitted, TraceEffect>;
using Completed = TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>;
using Rejected = TraceEvent<Mark::effect_rejected, TraceEffect, Enqueue>;
using Recorded = TraceEvent<Mark::result_recorded, TraceEffect, RecordedResult>;
using SafePoint = TraceEvent<Mark::safe_point, TraceEffect, Merged>;
using Accepted = TraceEvent<Mark::batch_accepted, TraceEffect>;
using ReplyAccepted = TraceEvent<Mark::local_reply_accepted, TraceEffect, OutboxAccepted>;
using Stopped = TraceEvent<Mark::stop_latched, Lease>;
using Finished = TraceEvent<Mark::program_finished, Lease, ExitKind>;
using Reserved = TraceEvent<Mark::reserved, Lease>;
using Released = TraceEvent<Mark::released, Lease>;
using Queued = TraceEvent<Mark::queued_user, std::monostate, std::string>;
using Refused = TraceEvent<Mark::admission_refused, std::monostate, AdmissionDenied>;
using Failed = TraceEvent<Mark::failure, TraceIdentity, FailureCode>;
using Stale = TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>;
using Illegal = TraceEvent<Mark::illegal, TraceIdentity, RejectedReduction>;
using Cleanup = TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>;
using PointSaved = TraceEvent<Mark::point_saved, TraceEffect>;
using PointDegraded = TraceEvent<Mark::point_degraded, TraceEffect>;

std::vector<TraceOp> submitted_ops(std::vector<Trace> const& traces) {
    std::vector<TraceOp> ops;
    for (auto const& event : collect<Submitted>(traces)) ops.push_back(event.subject.op);
    return ops;
}

std::vector<std::string> ticket_keys(std::vector<Trace> const& traces, bool submitted) {
    std::vector<std::string> keys;
    auto add = [&keys](Ticket const& ticket, TraceOp op) {
        keys.push_back(ticket.owner.turn_id + "/" + std::to_string(static_cast<int>(ticket.owner.kind))
            + "/" + std::to_string(ticket.owner.generation) + "/"
            + std::to_string(static_cast<int>(op)) + "/" + std::to_string(ticket.sequence));
    };
    if (submitted) {
        for (auto const& event : collect<Submitted>(traces)) add(event.subject.ticket, event.subject.op);
    } else {
        for (auto const& event : collect<Completed>(traces)) add(event.subject.ticket, event.subject.op);
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

std::optional<Lease> first_reserved(std::vector<Trace> const& traces) {
    auto const reserved = collect<Reserved>(traces);
    if (reserved.empty()) return std::nullopt;
    return reserved.front().subject;
}

std::optional<ExitKind> finished_exit(std::vector<Trace> const& traces) {
    auto const finished = collect<Finished>(traces);
    if (finished.empty()) return std::nullopt;
    return finished.front().status;
}

bool saw_refusal(std::vector<Trace> const& traces, Admission reason) {
    for (auto const& event : collect<Refused>(traces)) {
        if (event.status.reason == reason) return true;
    }
    return false;
}

bool saw_failure(std::vector<Trace> const& traces, FaultKind kind, Extent extent) {
    for (auto const& event : collect<Failed>(traces)) {
        if (event.status.kind == kind && event.status.extent == extent) return true;
    }
    return false;
}

bool saw_terminal_pending(std::vector<Trace> const& traces) {
    for (auto const& event : collect<Cleanup>(traces)) {
        if (event.status.memory != MemoryStatus::closed) return true;
    }
    return false;
}

template<class Predicate>
bool wait_until(Predicate predicate, std::chrono::milliseconds timeout = 4000ms) {
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return predicate();
}

bool idle(Resident const& resident) {
    return std::holds_alternative<Idle>(resident.snapshot().phase);
}

// ---------------------------------------------------------------- effect taking

void settle_open(Request<Open> const& request, Persistence persistence) {
    if (request.finish) request.finish(Terminal<Open>{Point{persistence}});
}

// Drives one complete answer-only chat turn: open -> preflight -> generate ->
// accept(answer) -> seal -> reply -> close(closed). Returns the close ticket.
struct SimpleTurn {
    bool ok = false;
    Ticket close_ticket{};
};

// Answers whatever the loop still asks for while the session quiesces, so a
// mid-turn stop can be observed instead of blocking on an unanswered request.
struct QuiescingEdge {
    void operator()(Request<Open>& request) const {
        if (request.finish) request.finish(Terminal<Open>{Point{Persistence::saved}});
    }
    void operator()(Request<OpenBackground>& request) const {
        if (request.finish) request.finish(Terminal<OpenBackground>{Point{Persistence::saved}});
    }
    void operator()(Request<Preflight>& request) const {
        if (request.finish) request.finish(PreflightResult{Prepared{}});
    }
    void operator()(Request<Compact>& request) const {
        if (request.finish) request.finish(Compact::Result{CompactionRefused{TextRef{1}}});
    }
    void operator()(Request<Interject>& request) const {
        if (request.finish) request.finish(Terminal<Interject>{Merged{0}});
    }
    void operator()(Request<Generate>& request) const {
        if (request.finish) request.finish(Terminal<Generate>{DraftRef{1}});
    }
    void operator()(Request<Accept>& request) const {
        if (request.finish) request.finish(AcceptResult{Answer{TextRef{1}}});
    }
    void operator()(Request<Invoke>& request) const {
        if (request.finish) {
            request.finish(Terminal<Invoke>{RecordedResult{request.input.id, true}});
        }
    }
    void operator()(Request<SealRound>& request) const {
        if (request.finish) request.finish(Terminal<SealRound>{Point{Persistence::saved}});
    }
    void operator()(Request<PresentUpdate>& request) const {
        if (request.finish) request.finish(Terminal<PresentUpdate>{UpdatePresented{}});
    }
    void operator()(Request<Reply>& request) const {
        if (request.finish) request.finish(Terminal<Reply>{OutboxAccepted{"quiesced"}});
    }
    void operator()(Request<CloseTurn>& request) const {
        if (request.finish) {
            request.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
        }
    }
};

Drain quiesce(Resident& resident, Port& port) {
    Drain drain;
    std::atomic<bool> joined{false};
    std::thread stopper{[&] {
        drain = resident.stop_and_join();
        joined.store(true);
    }};
    while (!joined.load()) {
        std::optional<Effect> effect = port.take(50ms);
        if (!effect) continue;
        std::visit(QuiescingEdge{}, *effect);
    }
    stopper.join();
    return drain;
}

// A setup failure must not leave the loop waiting for an unanswered request, so
// the case quiesces before it returns.
template<class Op>
std::optional<Request<Op>> take_or_quiesce(Resident& resident, Port& port, char const* what) {
    auto effect = port.take();
    if (effect) {
        if (auto* request = std::get_if<Request<Op>>(&*effect)) return *request;
        std::fprintf(stderr, "VERIFIER SETUP failed: unexpected effect kind for %s\n", what);
        ++failures;
        // We already took this request; quiesce cannot observe it again.
        // Settle its original callback before waiting for native shutdown.
        std::visit(QuiescingEdge{}, *effect);
    } else fail_message(what);
    quiesce(resident, port);
    return std::nullopt;
}

SimpleTurn run_simple_turn(Resident& resident, Port& port, std::string const& message_id,
    Persistence points = Persistence::saved) {
    SimpleTurn turn;
    if (resident.post(UserInput{message_id, "hello", "binding"}) != Enqueue::queued) {
        fail_message("simple turn could not enqueue its opening user");
        return turn;
    }
    auto open = take_or_quiesce<Open>(resident, port, "simple turn Open");
    if (!open) return turn;
    if (open->input.opening.message_id != message_id) fail_message("simple turn wrong opening");
    settle_open(*open, points);

    auto preflight = take_or_quiesce<Preflight>(resident, port, "simple turn Preflight");
    if (!preflight) return turn;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});

    auto generate = take_or_quiesce<Generate>(resident, port, "simple turn Generate");
    if (!generate) return turn;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{11}});

    auto accept = take_or_quiesce<Accept>(resident, port, "simple turn Accept");
    if (!accept) return turn;
    if (accept->finish) accept->finish(AcceptResult{Answer{TextRef{21}}});

    auto seal = take_or_quiesce<SealRound>(resident, port, "simple turn SealRound");
    if (!seal) return turn;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{points}});

    auto reply = take_or_quiesce<Reply>(resident, port, "simple turn Reply");
    if (!reply) return turn;
    if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"reply-" + message_id}});

    auto close = take_or_quiesce<CloseTurn>(resident, port, "simple turn CloseTurn");
    if (!close) return turn;
    turn.close_ticket = close->ticket;
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    turn.ok = true;
    return turn;
}

// ---------------------------------------------------------------- cases

// Decision priority is barrier, phase, draining work, then pending users before
// background; a chat turn is eligible when nothing blocks it.
void test_admission_priority() {
    View view{Idle{}, {}, 0, false};
    CHECK(view.admission(TurnKind::chat) == Admission::eligible);
    CHECK(view.admission(TurnKind::background) == Admission::eligible);

    view.pending_users = 3;
    CHECK(view.admission(TurnKind::chat) == Admission::eligible);
    CHECK(view.admission(TurnKind::background) == Admission::user_priority);

    view.other_work = true;
    CHECK(view.admission(TurnKind::chat) == Admission::draining);
    CHECK(view.admission(TurnKind::background) == Admission::draining);

    view.phase = Running{Lease{"t", TurnKind::chat, 1}};
    CHECK(view.admission(TurnKind::chat) == Admission::running);
    view.phase = Finalizing{Lease{"t", TurnKind::chat, 1}};
    CHECK(view.admission(TurnKind::background) == Admission::finalizing);

    view.barriers = {"quiesce"};
    CHECK(view.admission(TurnKind::chat) == Admission::barrier);
    CHECK(view.admission(TurnKind::background) == Admission::barrier);

    View idle_only{Idle{}, {}, 0, false};
    idle_only.barriers = {"a", "b"};
    CHECK(idle_only.admission(TurnKind::chat) == Admission::barrier);
}

// Invalid capacities fail before admission and leave no worker, effect or trace.
void test_invalid_limits() {
    Port port;
    Recorder recorder;
    bool threw = false;
    try {
        Resident resident{Limits{0, 4, 4}, {port.bind_effects(), recorder.bind_observer()}};
    } catch (std::invalid_argument const&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        Resident resident{Limits{4, 0, 4}, {port.bind_effects(), recorder.bind_observer()}};
    } catch (std::invalid_argument const&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        Resident resident{Limits{4, 4, 0}, {port.bind_effects(), recorder.bind_observer()}};
    } catch (std::invalid_argument const&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(port.pending() == 0);
    CHECK(recorder.size() == 0);
}

// Invalid posts start no work; a joined session refuses later ingress as closed.
void test_ingress_validation_and_closed_state() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{2, 8, 2}, {port.bind_effects(), recorder.bind_observer()}};

    CHECK(resident.post(UserInput{"", "text", "binding"}) == Enqueue::invalid);
    CHECK(resident.post(Barrier{"", true}) == Enqueue::invalid);
    CHECK(resident.post(Interrupt{Lease{"", TurnKind::chat, 1}}) == Enqueue::invalid);
    CHECK(resident.post(Interrupt{Lease{"t", TurnKind::chat, 0}}) == Enqueue::invalid);
    CHECK(resident.post(TaskFinished{Lease{"", TurnKind::chat, 1}}) == Enqueue::invalid);
    CHECK(wait_until([&] { return port.pending() == 0; }));
    CHECK(collect<Queued>(recorder.copy()).empty());

    // Even a barrier hold cannot turn an invalid post into queued work.
    CHECK(resident.post(Barrier{"hold", true}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().barriers.count("hold") == 1; }));
    CHECK(resident.post(UserInput{"", "text", "binding"}) == Enqueue::invalid);
    CHECK(collect<Queued>(recorder.copy()).empty());

    Drain const drain = resident.stop_and_join();
    CHECK(drain.clean);
    CHECK(resident.post(UserInput{"u9", "text", "binding"}) == Enqueue::closed);
    CHECK(resident.post(Barrier{"hold", false}) == Enqueue::closed);
}

// The bounded user queue refuses without queueing the refused input.
void test_user_queue_bound() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{1, 8, 2}, {port.bind_effects(), recorder.bind_observer()}};

    CHECK(resident.post(Barrier{"hold", true}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().barriers.count("hold") == 1; }));
    CHECK(resident.post(UserInput{"u1", "one", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));
    CHECK(resident.post(UserInput{"u2", "two", "binding"}) == Enqueue::full);

    CHECK(wait_until([&] { return collect<Queued>(recorder.copy()).size() == 1; }));
    std::vector<Trace> const traces = recorder.copy();
    CHECK(collect<Reserved>(traces).empty());
    CHECK(saw_refusal(traces, Admission::barrier));
    std::size_t queued_users = collect<Queued>(traces).size();
    CHECK(queued_users == 1); // only the accepted input was queued
    CHECK(resident.snapshot().pending_users == 1);

    CHECK(resident.post(Barrier{"hold", false}) == Enqueue::queued);
    auto open = take_or_quiesce<Open>(resident, port, "queue bound Open");
    if (open) {
        CHECK(open->input.opening.message_id == "u1");
        settle_open(*open, Persistence::saved);
    }
    CHECK(quiesce(resident, port).clean);
}

// Queued and reserved marks carry the documented subject/status and a null round.
void test_queued_and_reserved_shape() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{4, 8, 2}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "origin"}) == Enqueue::queued);

    CHECK(wait_until([&] { return !collect<Reserved>(recorder.copy()).empty(); }));
    std::vector<Trace> traces = recorder.copy();

    auto const queued = collect_rounds<Queued>(traces);
    CHECK(queued.size() == 1);
    if (!queued.empty()) {
        CHECK(queued.front().first.status == "u1"); // message id, never admission
        CHECK(!queued.front().second.has_value());
    }

    auto const reserved = collect_rounds<Reserved>(traces);
    CHECK(reserved.size() == 1);
    if (!reserved.empty()) {
        CHECK(reserved.front().first.subject.turn_id == "u1");
        CHECK(reserved.front().first.subject.kind == TurnKind::chat);
        CHECK(reserved.front().first.subject.generation == 1); // positive, advanced once
        CHECK(!reserved.front().second.has_value());
    }

    auto open = take_or_quiesce<Open>(resident, port, "reserved shape Open");
    if (open) {
        CHECK(open->ticket.owner.generation == 1);
        CHECK(open->ticket.sequence >= 1);
        settle_open(*open, Persistence::saved);
    }
    CHECK(quiesce(resident, port).clean);
}

// A complete two-round chat turn: one terminal per submitted request, declared
// round numbers, per-call results in order, then reply and close before release.
void test_ordinary_two_round_program() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    CHECK(open->input.opening.message_id == "u1");
    CHECK(open->input.opening.binding == "binding");
    settle_open(*open, Persistence::saved);

    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight round 1");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});

    auto generate = take_or_quiesce<Generate>(resident, port, "Generate round 1");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{31}});

    auto accept = take_or_quiesce<Accept>(resident, port, "Accept round 1");
    if (!accept) return;
    CHECK(accept->input.draft.value == 31);
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{5}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}});
    }

    auto first = take_or_quiesce<Invoke>(resident, port, "Invoke c1");
    if (!first) return;
    CHECK(first->input.batch.value == 5);
    CHECK(first->input.id.value == "c1");
    if (first->finish) first->finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});

    auto second = take_or_quiesce<Invoke>(resident, port, "Invoke c2");
    if (!second) return;
    CHECK(second->input.id.value == "c2");
    if (second->finish) second->finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, false}});

    auto batch_seal = take_or_quiesce<SealRound>(resident, port, "SealRound batch");
    if (!batch_seal) return;
    CHECK(std::holds_alternative<BatchRef>(batch_seal->input.round));
    if (batch_seal->finish) batch_seal->finish(Terminal<SealRound>{Point{Persistence::degraded}});

    auto second_preflight = take_or_quiesce<Preflight>(resident, port, "Preflight round 2");
    if (!second_preflight) return;
    if (second_preflight->finish) second_preflight->finish(PreflightResult{Prepared{}});

    auto second_generate = take_or_quiesce<Generate>(resident, port, "Generate round 2");
    if (!second_generate) return;
    if (second_generate->finish) second_generate->finish(Terminal<Generate>{DraftRef{32}});

    auto second_accept = take_or_quiesce<Accept>(resident, port, "Accept round 2");
    if (!second_accept) return;
    if (second_accept->finish) second_accept->finish(AcceptResult{Answer{TextRef{41}}});

    auto answer_seal = take_or_quiesce<SealRound>(resident, port, "SealRound answer");
    if (!answer_seal) return;
    CHECK(std::holds_alternative<AnswerRound>(answer_seal->input.round));
    if (answer_seal->finish) answer_seal->finish(Terminal<SealRound>{Point{Persistence::saved}});

    auto reply = take_or_quiesce<Reply>(resident, port, "Reply terminal");
    if (!reply) return;
    CHECK(reply->input.text.value == 41); // Reply is terminal only
    if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"r-41"}});

    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::completed);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    Drain const drain = resident.stop_and_join();
    CHECK(drain.clean);
    CHECK(drain.unresolved.empty());
    CHECK(!drain.terminal_close.has_value());

    std::vector<Trace> const traces = recorder.copy();
    std::vector<TraceOp> const expected{TraceOp::open, TraceOp::preflight, TraceOp::generate,
        TraceOp::accept, TraceOp::invoke, TraceOp::invoke, TraceOp::seal_round,
        TraceOp::preflight, TraceOp::generate, TraceOp::accept, TraceOp::seal_round,
        TraceOp::reply, TraceOp::close_turn};
    CHECK(submitted_ops(traces) == expected);

    // Exactly one typed terminal per admitted request.
    CHECK(ticket_keys(traces, true) == ticket_keys(traces, false));

    // Declared round numbers: round-scoped work only, 1-based.
    auto const submitted = collect_rounds<Submitted>(traces);
    std::vector<std::pair<TraceOp, std::optional<std::uint64_t>>> rounds;
    for (auto const& entry : submitted) rounds.emplace_back(entry.first.subject.op, entry.second);
    std::vector<std::pair<TraceOp, std::optional<std::uint64_t>>> const wanted{
        {TraceOp::open, std::nullopt},
        {TraceOp::preflight, std::uint64_t{1}},
        {TraceOp::generate, std::uint64_t{1}},
        {TraceOp::accept, std::uint64_t{1}},
        {TraceOp::invoke, std::uint64_t{1}},
        {TraceOp::invoke, std::uint64_t{1}},
        {TraceOp::seal_round, std::uint64_t{1}},
        {TraceOp::preflight, std::uint64_t{2}},
        {TraceOp::generate, std::uint64_t{2}},
        {TraceOp::accept, std::uint64_t{2}},
        {TraceOp::seal_round, std::uint64_t{2}},
        {TraceOp::reply, std::uint64_t{2}},
        {TraceOp::close_turn, std::nullopt}};
    CHECK(rounds == wanted);

    // Real per-call results in published order, including the failing call.
    auto const recorded = collect<Recorded>(traces);
    CHECK(recorded.size() == 2);
    if (recorded.size() == 2) {
        CHECK(recorded[0].status.id.value == "c1");
        CHECK(recorded[0].status.tool_ok);
        CHECK(recorded[1].status.id.value == "c2");
        CHECK(!recorded[1].status.tool_ok);
    }

    // Only observed durability is reported: open saved, round 1 degraded, answer
    // and close saved.
    CHECK(count_mark(traces, Mark::point_saved) == 3);
    CHECK(count_mark(traces, Mark::point_degraded) == 1);
    auto const reply_accepted = collect<ReplyAccepted>(traces);
    CHECK(reply_accepted.size() == 1);
    if (!reply_accepted.empty()) CHECK(reply_accepted.front().status.reply_id == "r-41");

    // Egress is queued before L1 closes, and release follows the close receipt.
    std::vector<Mark> const marks = marks_of(traces);
    CHECK(index_of(marks, Mark::local_reply_accepted) < index_of(marks, Mark::program_finished));
    CHECK(index_of(marks, Mark::program_finished) < index_of(marks, Mark::released));
    CHECK(count_mark(marks, Mark::released) == 1);
    CHECK(finished_exit(traces) == ExitKind::completed);
    CHECK(count_mark(marks, Mark::reserved) == 1);
    CHECK(marks.front() == Mark::queued_user);
}

// A stop after acceptance never cancels tools: every authorized call is issued
// once, its result committed, the round sealed, then the turn closes.
void test_stop_after_accept_keeps_authority() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{51}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{6}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}});
    }

    auto first = take_or_quiesce<Invoke>(resident, port, "Invoke c1");
    if (!first) return;
    std::optional<Lease> const lease = first_reserved(recorder.copy());
    CHECK(lease.has_value());
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued);
    CHECK(wait_until([&] { return count_mark(recorder.copy(), Mark::stop_latched) == 1; }));
    // A repeated matching stop is a no-op: it must not release or cancel a call.
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued);
    CHECK(!idle(resident));

    if (first->finish) first->finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    auto second = take_or_quiesce<Invoke>(resident, port, "Invoke c2 after latch");
    if (!second) return;
    CHECK(second->input.id.value == "c2");
    if (second->finish) second->finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, true}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound after latch");
    if (!seal) return;
    CHECK(std::holds_alternative<BatchRef>(seal->input.round));
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});

    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after latch");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::interrupted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    std::vector<Trace> const traces = recorder.copy();
    CHECK(port.cancelled_tickets().empty()); // accepted work is never cancelled
    CHECK(count_mark(traces, Mark::result_recorded) == 2);
    CHECK(count_mark(traces, Mark::stop_latched) == 1);
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::generate, TraceOp::accept, TraceOp::invoke, TraceOp::invoke,
        TraceOp::seal_round, TraceOp::close_turn})); // no successor model request
    CHECK(finished_exit(traces) == ExitKind::interrupted);
    CHECK(count_mark(traces, Mark::local_reply_accepted) == 0);

    auto const stopped = collect<Stopped>(traces);
    CHECK(stopped.size() == 1);
    if (!stopped.empty()) {
        CHECK(stopped.front().subject.turn_id == "u1");
        CHECK(stopped.front().subject.generation == 1);
    }
}

// A stop before publication abandons the private draft: one idempotent cancel of
// the outstanding generation and no Accept or successor model request.
void test_stop_before_accept_cancels_once() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    Ticket const generate_ticket = generate->ticket;

    std::optional<Lease> const lease = first_reserved(recorder.copy());
    CHECK(lease.has_value());
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued);
    CHECK(wait_until([&] { return port.cancelled_tickets().size() == 1; }));
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued); // repeated stop
    std::this_thread::sleep_for(50ms); // give a wrongful second cancel time to appear

    std::vector<Ticket> const cancelled = port.cancelled_tickets();
    CHECK(cancelled.size() == 1); // idempotent: never re-cancels the same generation
    if (!cancelled.empty()) {
        CHECK(cancelled.front().sequence == generate_ticket.sequence);
        CHECK(cancelled.front().owner.generation == generate_ticket.owner.generation);
        CHECK(cancelled.front().owner.turn_id == generate_ticket.owner.turn_id);
    }

    if (generate->finish) {
        generate->finish(Terminal<Generate>{Fault{FaultKind::cancelled, Extent::not_applied, "cancelled"}});
    }

    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after abandoned draft");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::interrupted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::not_attempted, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    Drain const drain = resident.stop_and_join();
    CHECK(drain.clean); // a cancelled draft is known not applied

    std::vector<Trace> const traces = recorder.copy();
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::generate, TraceOp::close_turn}));
    auto const interrupted = collect<Completed>(traces);
    CHECK(interrupted.size() == 4);
    CHECK(count_mark(traces, Mark::batch_accepted) == 0);
    CHECK(count_mark(traces, Mark::point_saved) == 1); // open only; close was not attempted
    CHECK(count_mark(traces, Mark::point_degraded) == 0);
    CHECK(finished_exit(traces) == ExitKind::interrupted);
}

// Duplicate and mismatched receipts never publish, free or retry work; their
// stale evidence points at the presented identity and the pre-mutation phase.
void test_stale_receipts_are_inert() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    Ticket const open_ticket = open->ticket;
    settle_open(*open, Persistence::saved);
    settle_open(*open, Persistence::saved); // duplicated terminal

    CHECK(wait_until([&] { return count_mark(recorder.copy(), Mark::stale) == 1; }));
    CHECK(resident.post(Interrupt{Lease{"ghost", TurnKind::chat, 7}}) == Enqueue::queued);
    CHECK(wait_until([&] { return count_mark(recorder.copy(), Mark::stale) == 2; }));
    CHECK(port.cancelled_tickets().empty()); // a stale owner cancels nothing
    CHECK(!idle(resident));

    std::vector<Trace> traces = recorder.copy();
    auto const stale = collect<Stale>(traces);
    CHECK(stale.size() == 2);
    if (stale.size() == 2) {
        // The duplicate completion is reported under its original ticket/stage.
        auto const* effect = std::get_if<TraceEffect>(&stale[0].subject);
        CHECK(effect != nullptr);
        if (effect != nullptr) {
            CHECK(effect->ticket.sequence == open_ticket.sequence);
            CHECK(effect->ticket.owner.turn_id == "u1");
            CHECK(effect->op == TraceOp::open);
        }
        CHECK(stale[0].status.attempted == Reduction::effect_completion);
        CHECK(stale[0].status.phase == ObservedPhase::running);

        // A stale scheduling event keeps the presented lease as its subject and
        // the live lease as its expectation.
        auto const* presented = std::get_if<Lease>(&stale[1].subject);
        CHECK(presented != nullptr);
        if (presented != nullptr) CHECK(presented->turn_id == "ghost");
        auto const* expected = std::get_if<Lease>(&stale[1].status.expected);
        CHECK(expected != nullptr);
        if (expected != nullptr) {
            CHECK(expected->turn_id == "u1");
            CHECK(expected->generation == 1);
        }
        CHECK(stale[1].status.attempted == Reduction::cancel);
        CHECK(stale[1].status.phase == ObservedPhase::running);
    }

    // One open submission, one observed point: the duplicate changed nothing.
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight}));
    CHECK(count_mark(traces, Mark::point_saved) == 1);

    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (preflight) {
        if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    }
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (generate) {
        if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{61}});
    }
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (accept) {
        if (accept->finish) accept->finish(AcceptResult{Answer{TextRef{71}}});
    }
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound");
    if (seal) {
        if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});
    }
    auto reply = take_or_quiesce<Reply>(resident, port, "Reply");
    if (reply) {
        if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"r1"}});
    }
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (close) {
        if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    }
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);
}

// A posted task receipt is not a force-release: while the close is outstanding it
// is diagnosed and the reservation stays owned until the close settles.
void test_external_task_receipt_does_not_release() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{81}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) accept->finish(AcceptResult{Answer{TextRef{91}}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});
    auto reply = take_or_quiesce<Reply>(resident, port, "Reply");
    if (!reply) return;
    if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"r1"}});
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (!close) return;

    std::optional<Lease> const lease = first_reserved(recorder.copy());
    CHECK(lease.has_value());
    if (lease) CHECK(resident.post(TaskFinished{*lease}) == Enqueue::queued);
    CHECK(wait_until([&] { return count_mark(recorder.copy(), Mark::illegal) == 1; }));
    CHECK(count_mark(recorder.copy(), Mark::released) == 0);
    CHECK(!idle(resident));

    std::vector<Trace> traces = recorder.copy();
    auto const illegal = collect<Illegal>(traces);
    CHECK(illegal.size() == 1);
    if (!illegal.empty()) {
        CHECK(illegal.front().status.attempted == Reduction::task_finished);
        CHECK(illegal.front().status.phase == ObservedPhase::finalizing);
        auto const* presented = std::get_if<Lease>(&illegal.front().subject);
        CHECK(presented != nullptr);
        if (presented != nullptr) CHECK(presented->turn_id == "u1");
        auto const* expected = std::get_if<Lease>(&illegal.front().status.expected);
        CHECK(expected != nullptr);
        if (expected != nullptr) CHECK(expected->generation == 1);
    }

    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);
    traces = recorder.copy();
    CHECK(count_mark(traces, Mark::released) == 1);
    CHECK(index_of(marks_of(traces), Mark::released) > index_of(marks_of(traces), Mark::program_finished));
}

// Unsupported compaction is reported, not replaced by a substitute policy.
void test_unsupported_compaction() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{NeedsCompaction{}});

    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after compaction advice");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::aborted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    std::vector<Trace> const traces = recorder.copy();
    // The unsupported advice is reported against the preflight that produced it;
    // the exact fault extent of that report is not pinned by this corpus.
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::close_turn})); // no substitute compact request
    auto const failed = collect<Failed>(traces);
    CHECK(failed.size() == 1);
    if (!failed.empty()) {
        CHECK(failed.front().status.kind == FaultKind::unsupported);
        auto const* effect = std::get_if<TraceEffect>(&failed.front().subject);
        CHECK(effect != nullptr);
        if (effect != nullptr) CHECK(effect->op == TraceOp::preflight);
    }
}

// A reservation whose task cannot start rolls back only itself: no L1 open, no
// close effect, and nothing left unresolved.
void test_open_rejection_rolls_back() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    port.once = Enqueue::full;
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    CHECK(wait_until([&] { return count_mark(recorder.copy(), Mark::released) == 1; }));
    CHECK(wait_until([&] { return idle(resident); }));
    Drain const drain = resident.stop_and_join();
    CHECK(drain.clean);
    CHECK(drain.unresolved.empty());

    std::vector<Trace> const traces = recorder.copy();
    CHECK(count_mark(traces, Mark::effect_submitted) == 0); // nothing crossed the boundary
    CHECK(count_mark(traces, Mark::effect_rejected) == 1);
    CHECK(saw_failure(traces, FaultKind::unavailable, Extent::not_applied));
    CHECK(submitted_ops(traces).empty());
    CHECK(finished_exit(traces) == ExitKind::aborted);

    auto const rejected = collect<Rejected>(traces);
    CHECK(rejected.size() == 1);
    if (!rejected.empty()) {
        CHECK(rejected.front().status == Enqueue::full);
        CHECK(rejected.front().subject.op == TraceOp::open);
    }
    auto const failed = collect<Failed>(traces);
    CHECK(failed.size() == 1);
    if (!failed.empty()) {
        auto const* effect = std::get_if<TraceEffect>(&failed.front().subject);
        CHECK(effect != nullptr);
        if (effect != nullptr) CHECK(effect->op == TraceOp::open);
    }
}

// A call refused at the boundary is reported, never retried, and its result is
// never recorded as if it had run.
void test_invoke_rejection_trace() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{101}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    port.once = Enqueue::closed; // arm before the asynchronous Accept receipt can issue Invoke
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{9}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}});
    }
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after refused invoke");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::aborted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    std::vector<Trace> const traces = recorder.copy();
    CHECK(port.pending() == 0); // the refused call was never re-queued
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::generate, TraceOp::accept, TraceOp::close_turn}));
    CHECK(count_mark(traces, Mark::result_recorded) == 0);
    CHECK(count_mark(traces, Mark::effect_rejected) == 1);
    CHECK(saw_failure(traces, FaultKind::cancelled, Extent::not_applied));
    auto const rejected = collect<Rejected>(traces);
    if (!rejected.empty()) {
        CHECK(rejected.front().subject.op == TraceOp::invoke);
        CHECK(rejected.front().status == Enqueue::closed);
    }
}

// A refused fold leaves the queued input for its own turn.
void test_refused_interjection_keeps_the_user() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight round 1");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate round 1");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{251}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept round 1");
    if (!accept) return;
    // A published batch keeps the turn alive into round 2, where a fold is legal.
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{7}, {CallId{"b1"}}, std::monostate{}}});
    }
    auto call = take_or_quiesce<Invoke>(resident, port, "Invoke round 1");
    if (!call) return;
    if (call->finish) call->finish(Terminal<Invoke>{RecordedResult{CallId{"b1"}, true}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound round 1");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});

    CHECK(resident.post(UserInput{"u2", "later", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));
    auto preflight2 = take_or_quiesce<Preflight>(resident, port, "Preflight round 2");
    if (!preflight2) return;
    if (preflight2->finish) preflight2->finish(PreflightResult{Prepared{}});
    auto interject = take_or_quiesce<Interject>(resident, port, "Interject round 2");
    if (!interject) return;
    CHECK(interject->input.prefix.size() == 1);
    if (!interject->input.prefix.empty()) CHECK(interject->input.prefix.front().message_id == "u2");
    if (interject->finish) {
        interject->finish(Terminal<Interject>{
            Fault{FaultKind::unavailable, Extent::not_applied, "append refused"}});
    }

    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after refused interject");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::aborted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    // The refused fold dequeued nothing: the queued input opens the next turn.
    auto next_open = take_or_quiesce<Open>(resident, port, "Open for the retained user");
    if (!next_open) return;
    CHECK(next_open->input.opening.message_id == "u2");
    if (next_open->finish) {
        next_open->finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "abort"}});
    }
    auto next_close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn for the retained user");
    if (next_close) {
        if (next_close->finish) {
            next_close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
        }
    }
    CHECK(resident.stop_and_join().clean);
    std::vector<Trace> const traces = recorder.copy();
    CHECK(count_mark(traces, Mark::safe_point) == 0);
    CHECK(count_mark(traces, Mark::reserved) == 2);
}

// Queued users are folded once, at a round-2 preflight, in arrival order, and only
// the acknowledged contiguous prefix leaves the queue.
void test_interjection_prefix_acknowledgement() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight round 1");
    if (!preflight) return;
    // A round-1 user is not folded during the first preflight or the open turn.
    CHECK(resident.post(UserInput{"early", "msg", "binding"}) == Enqueue::queued);
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate round 1");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{131}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept round 1");
    if (!accept) return;
    // A published batch keeps the turn alive into round 2, where a fold is legal.
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{6}, {CallId{"b3"}}, std::monostate{}}});
    }
    auto call = take_or_quiesce<Invoke>(resident, port, "Invoke round 1");
    if (!call) return;
    if (call->finish) call->finish(Terminal<Invoke>{RecordedResult{CallId{"b3"}, true}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound round 1");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});
    // No round-1 fold: the first six requests are the whole round-1 program. The
    // submission trace is emitted just after the effect reaches the port, so wait
    // for it to catch up with the effects this case has already driven.
    CHECK(wait_until([&] { return submitted_ops(recorder.copy()).size() >= 6; }));
    std::vector<TraceOp> const round_one = submitted_ops(recorder.copy());
    CHECK(round_one.size() >= 6);
    if (round_one.size() >= 6) {
        CHECK(std::vector<TraceOp>(round_one.begin(), round_one.begin() + 6)
            == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight, TraceOp::generate,
                TraceOp::accept, TraceOp::invoke, TraceOp::seal_round}));
    }

    auto preflight2 = take_or_quiesce<Preflight>(resident, port, "Preflight round 2");
    if (!preflight2) return;
    CHECK(resident.post(UserInput{"u2", "one", "binding"}) == Enqueue::queued);
    CHECK(resident.post(UserInput{"u3", "two", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 3; }));
    if (preflight2->finish) preflight2->finish(PreflightResult{Prepared{}});

    auto interject = take_or_quiesce<Interject>(resident, port, "Interject round 2");
    if (!interject) return;
    CHECK(interject->input.prefix.size() == 3);
    if (interject->input.prefix.size() == 3) {
        CHECK(interject->input.prefix[0].message_id == "early");
        CHECK(interject->input.prefix[1].message_id == "u2");
        CHECK(interject->input.prefix[2].message_id == "u3");
        CHECK(interject->input.prefix[1].text == "one");
        CHECK(interject->input.prefix[2].binding == "binding");
    }
    if (interject->finish) interject->finish(Terminal<Interject>{Merged{2}});
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));

    std::vector<Trace> traces = recorder.copy();
    auto const safe = collect<SafePoint>(traces);
    CHECK(safe.size() == 1);
    if (!safe.empty()) {
        CHECK(safe.front().status.acknowledged_prefix == 2); // committed count, not offered size
        CHECK(safe.front().subject.op == TraceOp::interject);
    }

    // Exactly one fold per round: a further queued user does not re-fold.
    CHECK(resident.post(UserInput{"u4", "three", "binding"}) == Enqueue::queued);
    auto preflight3 = take_or_quiesce<Preflight>(resident, port, "Preflight after append");
    if (!preflight3) return;
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 2; }));
    if (preflight3->finish) preflight3->finish(PreflightResult{Prepared{}});
    auto generate2 = take_or_quiesce<Generate>(resident, port, "Generate round 2");
    if (!generate2) return;
    if (generate2->finish) generate2->finish(Terminal<Generate>{DraftRef{132}});
    auto accept2 = take_or_quiesce<Accept>(resident, port, "Accept round 2");
    if (!accept2) return;
    if (accept2->finish) accept2->finish(AcceptResult{Answer{TextRef{142}}});
    auto seal2 = take_or_quiesce<SealRound>(resident, port, "SealRound round 2");
    if (!seal2) return;
    if (seal2->finish) seal2->finish(Terminal<SealRound>{Point{Persistence::saved}});
    auto reply = take_or_quiesce<Reply>(resident, port, "Reply round 2");
    if (!reply) return;
    if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"r2"}});
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (!close) return;
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    // The unacknowledged users drain as their own turn.
    auto next_open = take_or_quiesce<Open>(resident, port, "Open for the remaining user");
    if (!next_open) return;
    CHECK(next_open->input.opening.message_id == "u3");
    if (next_open->finish) {
        next_open->finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "abort"}});
    }
    auto next_close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn for the remaining user");
    if (next_close) {
        if (next_close->finish) {
            next_close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
        }
    }
    // The user queued after the fold also drains as its own turn.
    auto last_open = take_or_quiesce<Open>(resident, port, "Open for the user queued after the fold");
    if (last_open) {
        CHECK(last_open->input.opening.message_id == "u4");
        if (last_open->finish) {
            last_open->finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "abort"}});
        }
    }
    auto last_close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after the fold");
    if (last_close) {
        if (last_close->finish) {
            last_close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
        }
    }
    CHECK(resident.stop_and_join().clean);

    traces = recorder.copy();
    CHECK(count_mark(traces, Mark::safe_point) == 1); // one fold per round
    CHECK(count_mark(traces, Mark::reserved) == 3);
    CHECK(collect<Submitted>(traces).size() == 18);
}

// A zero acknowledgement leaves every queued user in place.
void test_interjection_zero_acknowledgement() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight round 1");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate round 1");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{151}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept round 1");
    if (!accept) return;
    // A published batch keeps the turn alive into round 2, where a fold is legal.
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{8}, {CallId{"b2"}}, std::monostate{}}});
    }
    auto call = take_or_quiesce<Invoke>(resident, port, "Invoke round 1");
    if (!call) return;
    if (call->finish) call->finish(Terminal<Invoke>{RecordedResult{CallId{"b2"}, true}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound round 1");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});

    CHECK(resident.post(UserInput{"u2", "one", "binding"}) == Enqueue::queued);
    auto preflight2 = take_or_quiesce<Preflight>(resident, port, "Preflight round 2");
    if (!preflight2) return;
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));
    if (preflight2->finish) preflight2->finish(PreflightResult{Prepared{}});
    auto interject = take_or_quiesce<Interject>(resident, port, "Interject round 2");
    if (!interject) return;
    if (interject->finish) interject->finish(Terminal<Interject>{Merged{0}});

    CHECK(wait_until([&] { return count_mark(recorder.copy(), Mark::safe_point) == 1; }));
    CHECK(resident.snapshot().pending_users == 1); // nothing was acknowledged

    // The preflight is recomputed once after the append, then the round continues.
    auto recomputed = take_or_quiesce<Preflight>(resident, port, "Preflight after append");
    if (!recomputed) return;
    if (recomputed->finish) recomputed->finish(PreflightResult{Prepared{}});
    auto generate2 = take_or_quiesce<Generate>(resident, port, "Generate round 2");
    if (!generate2) return;
    if (generate2->finish) generate2->finish(Terminal<Generate>{DraftRef{152}});
    auto accept2 = take_or_quiesce<Accept>(resident, port, "Accept round 2");
    if (!accept2) return;
    if (accept2->finish) accept2->finish(AcceptResult{Answer{TextRef{162}}});
    auto seal2 = take_or_quiesce<SealRound>(resident, port, "SealRound round 2");
    if (!seal2) return;
    if (seal2->finish) seal2->finish(Terminal<SealRound>{Point{Persistence::saved}});
    auto reply = take_or_quiesce<Reply>(resident, port, "Reply round 2");
    if (!reply) return;
    if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"r3"}});
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (!close) return;
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    auto next_open = take_or_quiesce<Open>(resident, port, "Open for the retained user");
    if (!next_open) return;
    CHECK(next_open->input.opening.message_id == "u2");
    if (next_open->finish) {
        next_open->finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "abort"}});
    }
    auto next_close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn for the retained user");
    if (next_close) {
        if (next_close->finish) {
            next_close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
        }
    }
    CHECK(resident.stop_and_join().clean);
    auto const safe = collect<SafePoint>(recorder.copy());
    CHECK(safe.size() == 1);
    if (!safe.empty()) CHECK(safe.front().status.acknowledged_prefix == 0);
}

// A confirmed batch presents its continuing text once, before the first call, and
// that local presentation update is never an outbox acceptance.
void test_mid_text_presentation() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{171}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{12}, {CallId{"c1"}, CallId{"c2"}}, MidTextRef{181}}});
    }

    auto present = take_or_quiesce<PresentUpdate>(resident, port, "PresentUpdate");
    if (!present) return;
    CHECK(present->input.text.value == 181); // the accepted batch's continuing text
    CHECK(port.pending() == 0);             // nothing may be issued before it settles
    if (present->finish) present->finish(Terminal<PresentUpdate>{UpdatePresented{}});

    auto first = take_or_quiesce<Invoke>(resident, port, "Invoke c1 after presentation");
    if (!first) return;
    CHECK(first->input.id.value == "c1");
    if (first->finish) first->finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    auto second = take_or_quiesce<Invoke>(resident, port, "Invoke c2 after presentation");
    if (!second) return;
    CHECK(second->input.id.value == "c2");
    if (second->finish) second->finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, true}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound batch");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});

    auto preflight2 = take_or_quiesce<Preflight>(resident, port, "Preflight round 2");
    if (!preflight2) return;
    if (preflight2->finish) preflight2->finish(PreflightResult{Prepared{}});
    auto generate2 = take_or_quiesce<Generate>(resident, port, "Generate round 2");
    if (!generate2) return;
    if (generate2->finish) generate2->finish(Terminal<Generate>{DraftRef{172}});
    auto accept2 = take_or_quiesce<Accept>(resident, port, "Accept round 2");
    if (!accept2) return;
    if (accept2->finish) accept2->finish(AcceptResult{Answer{TextRef{182}}});
    auto seal2 = take_or_quiesce<SealRound>(resident, port, "SealRound answer");
    if (!seal2) return;
    if (seal2->finish) seal2->finish(Terminal<SealRound>{Point{Persistence::saved}});
    auto reply = take_or_quiesce<Reply>(resident, port, "Reply terminal");
    if (!reply) return;
    CHECK(reply->input.text.value == 182);
    if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"r2"}});
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (!close) return;
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    std::vector<Trace> const traces = recorder.copy();
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::generate, TraceOp::accept, TraceOp::present_update, TraceOp::invoke,
        TraceOp::invoke, TraceOp::seal_round, TraceOp::preflight, TraceOp::generate,
        TraceOp::accept, TraceOp::seal_round, TraceOp::reply, TraceOp::close_turn}));

    // Presented once, in the accepted batch's round.
    std::size_t presented = 0;
    std::uint64_t present_round = 0;
    for (auto const& entry : collect_rounds<Submitted>(traces)) {
        if (entry.first.subject.op != TraceOp::present_update) continue;
        ++presented;
        present_round = entry.second.value_or(0);
    }
    CHECK(presented == 1);
    CHECK(present_round == 1);

    // Its settlement is an ordinary effect completion and it precedes the first
    // call: no Invoke is issued while the presentation is outstanding.
    std::size_t present_done = traces.size();
    std::size_t first_call = traces.size();
    for (std::size_t index = 0; index < traces.size(); ++index) {
        if (auto const* event = std::get_if<Completed>(&traces[index].observation)) {
            if (event->subject.op == TraceOp::present_update) {
                present_done = index;
                CHECK(std::holds_alternative<std::monostate>(event->status)); // "ok", not a close
            }
        }
        if (auto const* event = std::get_if<Submitted>(&traces[index].observation)) {
            if (event->subject.op == TraceOp::invoke) first_call = std::min(first_call, index);
        }
    }
    CHECK(present_done < first_call);

    // Only the terminal reply is an outbox acceptance.
    auto const accepted = collect<ReplyAccepted>(traces);
    CHECK(accepted.size() == 1);
    if (!accepted.empty()) CHECK(accepted.front().status.reply_id == "r2");
}

// A presentation fault is not a terminal-reply observation and authorizes no call.
void test_presentation_fault_is_not_egress() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{241}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{13}, {CallId{"c1"}}, MidTextRef{251}}});
    }

    auto present = take_or_quiesce<PresentUpdate>(resident, port, "PresentUpdate");
    if (!present) return;
    if (present->finish) {
        present->finish(Terminal<PresentUpdate>{
            Fault{FaultKind::transport, Extent::uncertain, "presentation lost"}});
    }

    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after presentation fault");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::aborted); // never completed as if presented
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    Drain const drain = resident.stop_and_join();
    CHECK(!drain.clean); // an uncertain presentation stays reportable
    CHECK(drain.unresolved.size() == 1);
    if (!drain.unresolved.empty()) {
        CHECK(drain.unresolved.front().kind == FaultKind::transport);
        CHECK(drain.unresolved.front().extent == Extent::uncertain);
    }

    std::vector<Trace> const traces = recorder.copy();
    // No call after an unsettled presentation, and no invented egress acceptance.
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::generate, TraceOp::accept, TraceOp::present_update, TraceOp::close_turn}));
    CHECK(count_mark(traces, Mark::local_reply_accepted) == 0);
    CHECK(count_mark(traces, Mark::result_recorded) == 0);
    bool reported = false;
    for (auto const& event : collect<Completed>(traces)) {
        if (event.subject.op != TraceOp::present_update) continue;
        auto const* code = std::get_if<FailureCode>(&event.status);
        if (code != nullptr) {
            CHECK(code->kind == FaultKind::transport); // not an outbox rejection
            CHECK(code->extent == Extent::uncertain);
            reported = true;
        }
    }
    CHECK(reported);
}

// An accepted batch is not discarded by a normal stop: its continuing text is
// still presented once, then its authorized calls run before the interrupted close.
void test_presentation_survives_stop() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{261}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{14}, {CallId{"c1"}}, MidTextRef{271}}});
    }

    std::optional<Lease> const lease = first_reserved(recorder.copy());
    CHECK(lease.has_value());
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued);
    CHECK(wait_until([&] { return count_mark(recorder.copy(), Mark::stop_latched) == 1; }));

    auto present = take_or_quiesce<PresentUpdate>(resident, port, "PresentUpdate after latch");
    if (!present) return;
    CHECK(present->input.text.value == 271);
    if (present->finish) present->finish(Terminal<PresentUpdate>{UpdatePresented{}});
    auto call = take_or_quiesce<Invoke>(resident, port, "Invoke after presentation");
    if (!call) return;
    CHECK(call->input.id.value == "c1");
    if (call->finish) call->finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound after latch");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after latch");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::interrupted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);
    std::vector<Trace> const traces = recorder.copy();
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::generate, TraceOp::accept, TraceOp::present_update, TraceOp::invoke,
        TraceOp::seal_round, TraceOp::close_turn}));
    CHECK(count_mark(traces, Mark::local_reply_accepted) == 0);
    CHECK(count_mark(traces, Mark::result_recorded) == 1);
    CHECK(count_mark(traces, Mark::stop_latched) == 1);
    CHECK(finished_exit(traces) == ExitKind::interrupted);
}

// A batch without continuing text skips the presentation entirely.
void test_batch_without_mid_text_presents_nothing() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{281}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{15}, {CallId{"c1"}}, std::monostate{}}});
    }

    auto call = take_or_quiesce<Invoke>(resident, port, "Invoke without presentation");
    if (!call) return;
    if (call->finish) call->finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});
    // Without continuing text the batch round leads straight into the next
    // preflight; end the turn there so the close is reached.
    auto preflight2 = take_or_quiesce<Preflight>(resident, port, "Preflight round 2");
    if (!preflight2) return;
    if (preflight2->finish) {
        preflight2->finish(Terminal<Preflight>{
            Fault{FaultKind::unavailable, Extent::not_applied, "abort"}});
    }
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::aborted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);
    std::vector<Trace> const traces = recorder.copy();
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::generate, TraceOp::accept, TraceOp::invoke, TraceOp::seal_round,
        TraceOp::preflight, TraceOp::close_turn}));
    for (TraceOp op : submitted_ops(traces)) CHECK(op != TraceOp::present_update);
}

// A presentation refused at the boundary is reported under its own ticket, never
// retried, and authorizes neither a call nor an egress acceptance.
void test_presentation_rejection_authorizes_nothing() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{291}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;

    port.once = Enqueue::full; // the presentation cannot cross the boundary
    if (accept->finish) {
        accept->finish(AcceptResult{Batch{BatchRef{16}, {CallId{"c1"}}, MidTextRef{301}}});
    }

    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after refused presentation");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::aborted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    Drain const drain = resident.stop_and_join();
    CHECK(drain.clean); // the refusal is known not applied, so nothing stays unknown
    CHECK(drain.unresolved.empty());

    std::vector<Trace> const traces = recorder.copy();
    CHECK(submitted_ops(traces) == (std::vector<TraceOp>{TraceOp::open, TraceOp::preflight,
        TraceOp::generate, TraceOp::accept, TraceOp::close_turn}));
    CHECK(count_mark(traces, Mark::result_recorded) == 0);
    CHECK(count_mark(traces, Mark::local_reply_accepted) == 0);
    auto const rejected = collect<Rejected>(traces);
    CHECK(rejected.size() == 1);
    if (!rejected.empty()) {
        CHECK(rejected.front().subject.op == TraceOp::present_update);
        CHECK(rejected.front().status == Enqueue::full);
    }
    bool refused = false;
    for (auto const& event : collect<Failed>(traces)) {
        auto const* effect = std::get_if<TraceEffect>(&event.subject);
        if (effect == nullptr || effect->op != TraceOp::present_update) continue;
        CHECK(event.status.extent == Extent::not_applied);
        refused = true;
    }
    CHECK(refused);
}

// A rejected outbox publish is not egress success: no local reply is invented.
void test_reply_fault_reports_no_egress() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{191}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) accept->finish(AcceptResult{Answer{TextRef{201}}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});
    auto reply = take_or_quiesce<Reply>(resident, port, "Reply");
    if (!reply) return;
    if (reply->finish) {
        reply->finish(Terminal<Reply>{Fault{FaultKind::outbox_rejected, Extent::not_applied, "full"}});
    }
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn after reply fault");
    if (!close) return;
    CHECK(close->input.kind == ExitKind::aborted);
    if (close->finish) close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);
    std::vector<Trace> const traces = recorder.copy();
    CHECK(count_mark(traces, Mark::local_reply_accepted) == 0);
    // A fault terminal is reported as the completed receipt of that operation.
    bool fault_reported = false;
    for (auto const& event : collect<Completed>(traces)) {
        if (event.subject.op != TraceOp::reply) continue;
        auto const* code = std::get_if<FailureCode>(&event.status);
        if (code != nullptr && code->kind == FaultKind::outbox_rejected
            && code->extent == Extent::not_applied) {
            fault_reported = true;
        }
    }
    CHECK(fault_reported);
    CHECK(submitted_ops(traces).size() == 7);
}

// A pending close is draining work: it refuses admission, is retried once under
// its original ticket as memory cleanup only, and clears when observed closed.
void test_pending_close_lifecycle() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{211}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) accept->finish(AcceptResult{Answer{TextRef{221}}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});
    auto reply = take_or_quiesce<Reply>(resident, port, "Reply");
    if (!reply) return;
    if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"r1"}});
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (!close) return;
    Ticket const original = close->ticket;
    if (close->finish) {
        close->finish(CloseReceipt{ClosePending{"flush failed"}, ClosePoint::not_attempted,
            CloseDiagnostic{FaultKind::closure_pending, "flush failed"}});
    }

    CHECK(wait_until([&] { return idle(resident) && resident.snapshot().other_work; }));
    std::vector<Trace> traces = recorder.copy();
    CHECK(count_mark(traces, Mark::released) == 1);
    CHECK(saw_terminal_pending(traces));
    // A skipped close point is never reported as a save.
    auto const close_points = collect_rounds<PointSaved>(traces);
    for (auto const& entry : close_points) CHECK(entry.first.subject.op != TraceOp::close_turn);
    auto const degraded = collect<PointDegraded>(traces);
    for (auto const& event : degraded) CHECK(event.subject.op != TraceOp::close_turn);

    auto const cleanup = collect<Cleanup>(traces);
    CHECK(!cleanup.empty());
    if (!cleanup.empty()) {
        CHECK(cleanup.back().status.memory == MemoryStatus::pending);
        CHECK(cleanup.back().status.checkpoint == ClosePoint::not_attempted);
        CHECK(cleanup.back().subject.ticket.sequence == original.sequence);
    }

    CHECK(resident.post(UserInput{"u2", "again", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return saw_refusal(recorder.copy(), Admission::draining); }));
    CHECK(collect<Reserved>(recorder.copy()).size() == 1); // no successor reserved

    std::size_t const submitted_before = collect<Submitted>(recorder.copy()).size();
    std::size_t const replies_before = count_mark(recorder.copy(), Mark::local_reply_accepted);
    std::thread stopper{[&] { (void)resident.stop_and_join(); }};
    auto retried = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn retry");
    if (retried) {
        CHECK(retried->ticket.sequence == original.sequence);
        CHECK(retried->ticket.owner.generation == original.owner.generation);
        CHECK(retried->ticket.owner.turn_id == original.owner.turn_id);
        CHECK(retried->input.kind == ExitKind::completed); // memory cleanup only
        if (retried->finish) {
            retried->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
        }
    }
    stopper.join();

    traces = recorder.copy();
    // The retry is the only new request: no tool, reply or model call repeats.
    CHECK(collect<Submitted>(traces).size() == submitted_before + 1);
    CHECK(count_mark(traces, Mark::local_reply_accepted) == replies_before);
    CHECK(count_mark(traces, Mark::result_recorded) == 0);
    CHECK(port.pending() == 0);
}

// An unconfirmed close is terminal for the session: it fences admission, is never
// retried or queried, and a late receipt cannot lift it.
void test_unconfirmed_close_is_terminal() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    auto open = take_or_quiesce<Open>(resident, port, "Open");
    if (!open) return;
    settle_open(*open, Persistence::saved);
    auto preflight = take_or_quiesce<Preflight>(resident, port, "Preflight");
    if (!preflight) return;
    if (preflight->finish) preflight->finish(PreflightResult{Prepared{}});
    auto generate = take_or_quiesce<Generate>(resident, port, "Generate");
    if (!generate) return;
    if (generate->finish) generate->finish(Terminal<Generate>{DraftRef{231}});
    auto accept = take_or_quiesce<Accept>(resident, port, "Accept");
    if (!accept) return;
    if (accept->finish) accept->finish(AcceptResult{Answer{TextRef{241}}});
    auto seal = take_or_quiesce<SealRound>(resident, port, "SealRound");
    if (!seal) return;
    if (seal->finish) seal->finish(Terminal<SealRound>{Point{Persistence::saved}});
    auto reply = take_or_quiesce<Reply>(resident, port, "Reply");
    if (!reply) return;
    if (reply->finish) reply->finish(Terminal<Reply>{OutboxAccepted{"r1"}});
    auto close = take_or_quiesce<CloseTurn>(resident, port, "CloseTurn");
    if (!close) return;
    Ticket const original = close->ticket;
    if (close->finish) {
        close->finish(CloseReceipt{CloseUnconfirmed{"observation lost"}, ClosePoint::unconfirmed,
            CloseDiagnostic{FaultKind::transport, "observation lost"}});
    }

    CHECK(wait_until([&] { return idle(resident) && resident.snapshot().other_work; }));
    // A late "closed" receipt for the same ticket must not lift the fence.
    if (close->finish) {
        close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    }
    CHECK(wait_until([&] { return count_mark(recorder.copy(), Mark::stale) >= 1; }));

    std::vector<Trace> traces = recorder.copy();
    CHECK(count_mark(traces, Mark::released) == 1);
    CHECK(saw_terminal_pending(traces));
    auto const late_points = collect<PointSaved>(traces);
    for (auto const& event : late_points) CHECK(event.subject.op != TraceOp::close_turn);

    CHECK(resident.post(UserInput{"u2", "again", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return saw_refusal(recorder.copy(), Admission::draining); }));
    CHECK(collect<Reserved>(recorder.copy()).size() == 1);

    Drain const drain = resident.stop_and_join();
    CHECK(!drain.clean);
    CHECK(drain.terminal_close.has_value());
    if (drain.terminal_close.has_value()) {
        CHECK(drain.terminal_close->original.sequence == original.sequence);
        CHECK(drain.terminal_close->original.owner.generation == original.owner.generation);
        CHECK(drain.terminal_close->checkpoint == ClosePoint::unconfirmed);
        CHECK(!drain.terminal_close->memory.reason.empty());
    }
    CHECK(port.pending() == 0); // no retry, no settlement query
    CHECK(idle(resident));
    CHECK(resident.snapshot().other_work); // the fence survives teardown
    CHECK(resident.post(UserInput{"u3", "again", "binding"}) == Enqueue::closed);
}

// A second turn reserves the next generation and never reuses a sequence.
void test_second_turn_advances_generation() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    SimpleTurn const first = run_simple_turn(resident, port, "first");
    CHECK(first.ok);
    CHECK(wait_until([&] { return idle(resident); }));

    CHECK(resident.post(UserInput{"second", "hello", "binding"}) == Enqueue::queued);
    auto open = take_or_quiesce<Open>(resident, port, "second turn Open");
    if (!open) return;
    CHECK(open->ticket.owner.turn_id == "second");
    CHECK(open->ticket.owner.generation == 2);
    if (open->finish) {
        open->finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "abort"}});
    }
    auto close = take_or_quiesce<CloseTurn>(resident, port, "second turn CloseTurn");
    if (close) {
        if (close->finish) {
            close->finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
        }
    }
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    std::vector<Trace> const traces = recorder.copy();
    auto const reserved = collect<Reserved>(traces);
    CHECK(reserved.size() == 2);
    if (reserved.size() == 2) {
        CHECK(reserved[0].subject.generation == 1);
        CHECK(reserved[1].subject.generation == 2);
        CHECK(reserved[0].subject.turn_id == "first");
    }
    std::vector<std::uint64_t> sequences;
    for (auto const& event : collect<Submitted>(traces)) {
        sequences.push_back(event.subject.ticket.sequence);
    }
    for (std::size_t index = 1; index < sequences.size(); ++index) {
        CHECK(sequences[index] > sequences[index - 1]); // never reused in a session
    }
    CHECK(ticket_keys(traces, true) == ticket_keys(traces, false));
}

// Quiescence is idempotent and later ingress is refused.
void test_stop_and_join_is_idempotent() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 16, 4}, {port.bind_effects(), recorder.bind_observer()}};
    SimpleTurn const turn = run_simple_turn(resident, port, "u1");
    CHECK(turn.ok);
    CHECK(wait_until([&] { return idle(resident); }));

    Drain const first = resident.stop_and_join();
    std::size_t const trace_count = recorder.size();
    Drain const second = resident.stop_and_join();
    CHECK(first.clean);
    CHECK(second.clean);
    CHECK(second.unresolved.size() == first.unresolved.size());
    CHECK(!second.terminal_close.has_value());
    CHECK(recorder.size() == trace_count); // a joined session emits nothing more
    CHECK(resident.post(UserInput{"u2", "again", "binding"}) == Enqueue::closed);
    CHECK(idle(resident));
}

// An observer with a bounded but non-trivial cost per trace: the loop stays
// nonblocking, but its post-lock reduction work is long enough for a concurrent
// quiescence request to land between the two.
struct SlowRecorder final {
private:
  ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, SlowRecorder> observer_slot_{this};
public:
  [[nodiscard]] auto bind_observer() { return observer_slot_.bind_observer(); }
    void observe(Trace trace) noexcept {
        auto const deadline = std::chrono::steady_clock::now() + 20us;
        while (std::chrono::steady_clock::now() < deadline) {
            // bounded spin only
        }
        std::lock_guard<std::mutex> lock{mu_};
        traces.push_back(trace);
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock{mu_};
        return traces.size();
    }

private:
    mutable std::mutex mu_;
    std::vector<Trace> traces;
};

// Concurrent ingress is thread-safe and cannot keep a quiesced session alive.
void test_concurrent_duplicate_user_transfers_once() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{1, 32, 2}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(Barrier{"hold", true}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().barriers.contains("hold"); }));
    std::atomic<bool> start{false};
    std::atomic<int> queued{0}, duplicate{0}, other{0};
    std::vector<std::thread> producers;
    for (int i = 0; i < 8; ++i) {
        producers.emplace_back([&] {
            while (!start.load()) std::this_thread::yield();
            auto result = resident.post(UserInput{"same", "text", "route"});
            if (result == Enqueue::queued) ++queued;
            else if (result == Enqueue::duplicate) ++duplicate;
            else ++other;
        });
    }
    start.store(true);
    for (auto& producer : producers) producer.join();
    CHECK(queued == 1 && duplicate == 7 && other == 0);
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));
    CHECK(resident.post(UserInput{"different", "text", "route"}) == Enqueue::full);
    CHECK(resident.stop_and_join().clean);
}

void test_concurrent_ingress_during_stop() {
    std::atomic<bool> finished{false};
    std::thread watchdog{[&] {
        auto const deadline = std::chrono::steady_clock::now() + 25s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (finished.load()) return;
            std::this_thread::sleep_for(5ms);
        }
        std::fprintf(stderr, "VERIFIER: stop_and_join did not quiesce a loaded session\n");
        std::_Exit(3);
    }};

    for (int round = 0; round < 24; ++round) {
        Port port;
        SlowRecorder recorder;
        port.always = Enqueue::full; // no effect can be outstanding, so shutdown is bounded
        Resident resident{Limits{64, 256, 4}, {port.bind_effects(), recorder.bind_observer()}};

        std::atomic<bool> release_posters{false};
        std::vector<std::thread> posters;
        for (int worker = 0; worker < 3; ++worker) {
            posters.emplace_back([&resident, &release_posters, worker] {
                int index = 0;
                while (!release_posters.load()) {
                    resident.post(Barrier{"b" + std::to_string(worker), (index % 2) == 0});
                    resident.post(UserInput{
                        "u" + std::to_string(worker) + "-" + std::to_string(index), "text",
                        "binding"});
                    ++index;
                }
            });
        }
        std::this_thread::sleep_for(2000us);
        Drain const drain = resident.stop_and_join(); // concurrent quiescence request
        release_posters.store(true);
        for (auto& poster : posters) poster.join();

        CHECK(drain.clean);
        CHECK(!drain.terminal_close.has_value());
        CHECK(idle(resident));
        CHECK(resident.post(UserInput{"late", "text", "binding"}) == Enqueue::closed);
        CHECK(resident.stop_and_join().clean);
    }
    finished.store(true);
    watchdog.join();
}

void test_native_timer_one_terminal_per_transfer() {
    Port port;
    Recorder recorder;
    std::mutex mutex;
    std::vector<TimerReceipt> receipts;
    auto offer = [&](std::uint64_t id, std::uint64_t delay) {
        return TimerOffer{id, delay, ::pal::native_v1::ReceiptSink<TimerReceipt>{[&](TimerReceipt receipt) {
            std::lock_guard lock{mutex}; receipts.push_back(receipt);
        }}};
    };
    auto snapshot = [&] { std::lock_guard lock{mutex}; return receipts; };
    Resident resident{Limits{2, 2, 1}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.schedule_timer(offer(0, 0)) == Enqueue::invalid);
    CHECK(resident.schedule_timer(offer(1, 60000)) == Enqueue::queued);
    CHECK(resident.schedule_timer(offer(2, 60000)) == Enqueue::queued);
    CHECK(resident.schedule_timer(offer(3, 0)) == Enqueue::full);
    CHECK(resident.cancel_timer(1));
    CHECK(wait_until([&] { return snapshot().size() == 1; }));
    CHECK(!resident.cancel_timer(1));
    CHECK(resident.schedule_timer(offer(1, 0)) == Enqueue::invalid);
    CHECK(resident.schedule_timer(offer(3, 0)) == Enqueue::queued);
    CHECK(wait_until([&] { return snapshot().size() == 2; }));
    resident.request_stop();
    CHECK(resident.stop_and_join().clean);
    auto final = snapshot();
    CHECK(final.size() == 3);
    if (final.size() == 3) {
        CHECK(final[0].identity == 1 && final[0].disposition == TimerDisposition::cancelled);
        CHECK(final[1].identity == 3 && final[1].disposition == TimerDisposition::due);
        CHECK(final[2].identity == 2 && final[2].disposition == TimerDisposition::shutdown);
    }
    CHECK(resident.schedule_timer(offer(4, 0)) == Enqueue::closed);
    CHECK(port.pending() == 0);
}

void test_concurrent_timer_cancel_and_shutdown() {
    for (int round = 0; round < 12; ++round) {
        Port port;
        Recorder recorder;
        std::mutex mutex;
        std::vector<TimerReceipt> receipts;
        std::vector<std::uint64_t> accepted;
        Resident resident{Limits{1, 16, 1}, {port.bind_effects(), recorder.bind_observer()}};
        std::atomic<std::uint64_t> latest{0};
        std::atomic<bool> stop{false};
        std::thread producer{[&] {
            for (std::uint64_t id = 1; !stop.load(); ++id) {
                auto result = resident.schedule_timer(TimerOffer{id, 60000, ::pal::native_v1::ReceiptSink<TimerReceipt>{[&](TimerReceipt value) {
                    std::lock_guard lock{mutex}; receipts.push_back(value);
                }}});
                if (result == Enqueue::closed) break;
                if (result == Enqueue::queued) { accepted.push_back(id); latest.store(id); }
                else std::this_thread::yield();
            }
        }};
        std::thread canceller{[&] {
            while (!stop.load()) {
                auto id = latest.load();
                if (id) (void)resident.cancel_timer(id);
                std::this_thread::yield();
            }
        }};
        CHECK(wait_until([&] { return latest.load() != 0; }));
        std::this_thread::sleep_for(2ms);
        CHECK(resident.stop_and_join().clean);
        stop.store(true);
        producer.join(); canceller.join();
        std::vector<std::uint64_t> settled;
        for (auto const& receipt : receipts) {
            settled.push_back(receipt.identity);
            CHECK(receipt.disposition == TimerDisposition::cancelled || receipt.disposition == TimerDisposition::shutdown);
        }
        std::sort(settled.begin(), settled.end());
        CHECK(settled == accepted);
    }
}

void test_concurrent_control_claims_join_every_transferred_hold() {
    for (int iteration = 0; iteration < 8; ++iteration) {
        Port port;
        Recorder recorder;
        Resident resident{Limits{2, 8, 1}, {port.bind_effects(), recorder.bind_observer()}};
        std::atomic<unsigned> accepted{0}, decisions{0}, claims{0}, released{0}, failed_releases{0};
        std::thread producer([&] {
            for (std::uint64_t reference = 1; reference <= 2000; ++reference) {
                auto lease = ControlLease{reference, ControlWorkKind::context_change};
                auto disposition = resident.post(ControlOffer{lease, 0, ::pal::native_v1::ReceiptSink<ControlClaimReceipt>{[&, lease](ControlClaimReceipt receipt) {
                    ++decisions;
                    if (!std::holds_alternative<ControlClaimed>(receipt)) return;
                    ++claims;
                    auto result = resident.release_control(ControlRelease{lease, ::pal::native_v1::ReceiptSink<ControlReleaseDisposition>{[&](ControlReleaseDisposition terminal) {
                        if (terminal == ControlReleaseDisposition::released) ++released;
                        else ++failed_releases;
                    }}});
                    if (result != Enqueue::queued) {
                        ++failed_releases;
                        resident.abandon_control_owner();
                    }
                }}});
                if (disposition == Enqueue::queued) ++accepted;
                if (disposition == Enqueue::closed) break;
                if (disposition == Enqueue::full) std::this_thread::yield();
            }
        });
        CHECK(wait_until([&] { return accepted.load() > 0; }));
        std::this_thread::sleep_for(2ms);
        CHECK(resident.stop_and_join().clean);
        producer.join();
        CHECK(decisions.load() == accepted.load());
        CHECK(claims.load() == released.load());
        CHECK(failed_releases.load() == 0);
    }
}

} // namespace

int main() {
    // Each case announces itself so a failing or blocking case is identifiable.
#define CASE(fn)                     \
    do {                             \
        std::fprintf(stderr, "== %s\n", #fn); \
        fn();                        \
    } while (0)
    CASE(test_admission_priority);
    CASE(test_invalid_limits);
    CASE(test_ingress_validation_and_closed_state);
    CASE(test_user_queue_bound);
    CASE(test_queued_and_reserved_shape);
    CASE(test_ordinary_two_round_program);
    CASE(test_stop_after_accept_keeps_authority);
    CASE(test_stop_before_accept_cancels_once);
    CASE(test_stale_receipts_are_inert);
    CASE(test_external_task_receipt_does_not_release);
    CASE(test_unsupported_compaction);
    CASE(test_open_rejection_rolls_back);
    CASE(test_invoke_rejection_trace);
    CASE(test_refused_interjection_keeps_the_user);
    CASE(test_interjection_prefix_acknowledgement);
    CASE(test_interjection_zero_acknowledgement);
    CASE(test_mid_text_presentation);
    CASE(test_presentation_fault_is_not_egress);
    CASE(test_presentation_survives_stop);
    CASE(test_batch_without_mid_text_presents_nothing);
    CASE(test_presentation_rejection_authorizes_nothing);
    CASE(test_reply_fault_reports_no_egress);
    CASE(test_pending_close_lifecycle);
    CASE(test_unconfirmed_close_is_terminal);
    CASE(test_second_turn_advances_generation);
    CASE(test_stop_and_join_is_idempotent);
    CASE(test_concurrent_duplicate_user_transfers_once);
    CASE(test_concurrent_ingress_during_stop);
    CASE(test_native_timer_one_terminal_per_transfer);
    CASE(test_concurrent_timer_cancel_and_shutdown);
    CASE(test_concurrent_control_claims_join_every_transferred_hold);
#undef CASE

    if (failures != 0) {
        std::fprintf(stderr, "resident kernel verifier: %d failed check(s)\n", failures);
        return 1;
    }
    std::printf("resident kernel verifier: all checks passed\n");
    return 0;
}
