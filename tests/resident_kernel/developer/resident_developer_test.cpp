// Focused developer tests for the native resident kernel.
//
// The fake port stands in for the borrowed edge: it receives one owned effect at a
// time and the test settles it with an explicit typed terminal, so every assertion
// is about resident decisions rather than Python behaviour.

#include "pal_native/resident.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

using namespace pal::native_v1;
using namespace std::chrono_literals;

using PreflightResult = Preflight::Result;
using AcceptResult = std::variant<Batch, Answer>;

int failures = 0;

void check(bool ok, char const* expression, char const* file, int line) {
    if (ok) return;
    std::fprintf(stderr, "CHECK failed %s:%d: %s\n", file, line, expression);
    ++failures;
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)

// Takes the next submitted effect and binds it to a typed request copy.
#define TAKE(port, Op, var)                                                       \
    auto var = [&]() -> Request<Op> {                                             \
        auto effect_ = (port).take();                                             \
        auto* request_ = effect_ ? std::get_if<Request<Op>>(&*effect_) : nullptr; \
        check(request_ != nullptr, "expected " #Op " request", __FILE__, __LINE__); \
        if (!request_) std::abort();                                              \
        return *request_;                                                         \
    }()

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

    std::vector<Mark> marks() const {
        std::lock_guard<std::mutex> lock{mu_};
        std::vector<Mark> result;
        for (auto const& trace : traces) {
            result.push_back(std::visit(
                [](auto const& event) { return std::decay_t<decltype(event)>::mark; },
                trace.observation));
        }
        return result;
    }

private:
    mutable std::mutex mu_;
    std::vector<Trace> traces;
};

struct BackgroundReceipts {
    void record(BackgroundReceipt receipt) {
        std::lock_guard<std::mutex> lock{mu};
        receipts.push_back(std::move(receipt));
    }
    BackgroundOffer offer(std::string id, std::uint64_t ref) {
        return {{std::move(id), ref}, ::pal::native_v1::ReceiptSink<BackgroundReceipt>{[this](BackgroundReceipt receipt) {
            record(std::move(receipt));
        }}};
    }
    std::vector<BackgroundReceipt> copy() {
        std::lock_guard<std::mutex> lock{mu};
        return receipts;
    }
    std::mutex mu;
    std::vector<BackgroundReceipt> receipts;
};

struct Port final {
private:
  ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, Port> effects_slot_{this};
public:
  [[nodiscard]] auto bind_effects() { return effects_slot_.bind_effects(); }
    Enqueue submit(Effect effect) noexcept {
        std::lock_guard<std::mutex> lock{mu_};
        if (reject != Enqueue::queued) return reject;
        queue.push_back(std::move(effect));
        cv_.notify_all();
        return Enqueue::queued;
    }

    void cancel_generation(Ticket ticket) noexcept {
        std::lock_guard<std::mutex> lock{mu_};
        cancelled.push_back(ticket);
    }

    std::optional<Effect> take(std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock<std::mutex> lock{mu_};
        if (!cv_.wait_for(lock, timeout, [this] { return !queue.empty(); })) return std::nullopt;
        Effect effect = std::move(queue.front());
        queue.pop_front();
        return effect;
    }

    std::size_t pending() {
        std::lock_guard<std::mutex> lock{mu_};
        return queue.size();
    }

    std::size_t cancel_count() {
        std::lock_guard<std::mutex> lock{mu_};
        return cancelled.size();
    }

    Ticket cancelled_ticket() {
        std::lock_guard<std::mutex> lock{mu_};
        return cancelled.empty() ? Ticket{} : cancelled.front();
    }

    Enqueue reject = Enqueue::queued;

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Effect> queue;
    std::vector<Ticket> cancelled;
};

template<class Predicate>
bool wait_until(Predicate predicate, std::chrono::milliseconds timeout = 2000ms) {
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return predicate();
}

bool has_mark(std::vector<Mark> const& marks, Mark mark) {
    for (Mark candidate : marks) {
        if (candidate == mark) return true;
    }
    return false;
}

std::size_t count_mark(std::vector<Mark> const& marks, Mark mark) {
    std::size_t total = 0;
    for (Mark candidate : marks) {
        if (candidate == mark) ++total;
    }
    return total;
}

std::size_t index_of(std::vector<Mark> const& marks, Mark mark) {
    for (std::size_t index = 0; index < marks.size(); ++index) {
        if (marks[index] == mark) return index;
    }
    return marks.size();
}

std::optional<Lease> reserved_lease(Recorder const& recorder) {
    for (auto const& trace : recorder.copy()) {
        if (auto const* event = std::get_if<TraceEvent<Mark::reserved, Lease>>(&trace.observation)) {
            return event->subject;
        }
    }
    return std::nullopt;
}

std::optional<ExitKind> finished_exit(Recorder const& recorder) {
    for (auto const& trace : recorder.copy()) {
        if (auto const* event = std::get_if<TraceEvent<Mark::program_finished, Lease, ExitKind>>(
                &trace.observation)) {
            return event->status;
        }
    }
    return std::nullopt;
}

bool refused_with(Recorder const& recorder, Admission reason) {
    for (auto const& trace : recorder.copy()) {
        if (auto const* event = std::get_if<TraceEvent<Mark::admission_refused, std::monostate,
                AdmissionDenied>>(&trace.observation)) {
            if (event->status.reason == reason) return true;
        }
    }
    return false;
}

bool failed_with(Recorder const& recorder, FaultKind kind) {
    for (auto const& trace : recorder.copy()) {
        if (auto const* event = std::get_if<TraceEvent<Mark::failure, TraceIdentity, FailureCode>>(
                &trace.observation)) {
            if (event->status.kind == kind) return true;
        }
    }
    return false;
}

bool idle(Resident& resident) {
    return std::holds_alternative<Idle>(resident.snapshot().phase);
}

std::size_t submitted_ops(Recorder const& recorder, TraceOp op) {
    std::size_t total = 0;
    for (auto const& trace : recorder.copy()) {
        if (auto const* event = std::get_if<TraceEvent<Mark::effect_submitted, TraceEffect>>(
                &trace.observation)) {
            if (event->subject.op == op) ++total;
        }
    }
    return total;
}

std::vector<TraceOp> submitted_sequence(Recorder const& recorder) {
    std::vector<TraceOp> sequence;
    for (auto const& trace : recorder.copy()) {
        if (auto const* event = std::get_if<TraceEvent<Mark::effect_submitted, TraceEffect>>(
                &trace.observation)) {
            sequence.push_back(event->subject.op);
        }
    }
    return sequence;
}

// ---- admission() decision table ----
void test_admission_table() {
    View view;
    view.phase = Idle{};
    CHECK(view.admission(TurnKind::chat) == Admission::eligible);

    view.pending_users = 2;
    CHECK(view.admission(TurnKind::chat) == Admission::eligible);
    CHECK(view.admission(TurnKind::background) == Admission::user_priority);

    view.other_work = true;
    CHECK(view.admission(TurnKind::chat) == Admission::draining);

    view.barriers.insert("quiesce");
    CHECK(view.admission(TurnKind::chat) == Admission::barrier);
    CHECK(view.admission(TurnKind::background) == Admission::barrier);

    view.barriers.clear();
    view.other_work = false;
    view.phase = Running{Lease{"t1", TurnKind::chat, 1}};
    CHECK(view.admission(TurnKind::chat) == Admission::running);

    view.phase = Finalizing{Lease{"t1", TurnKind::chat, 1}};
    CHECK(view.admission(TurnKind::background) == Admission::finalizing);
}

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
        Resident resident{Limits{4, 4, 0}, {port.bind_effects(), recorder.bind_observer()}};
    } catch (std::invalid_argument const&) {
        threw = true;
    }
    CHECK(threw);
}

void test_ingress_validation_and_capacity() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 4, 2}, {port.bind_effects(), recorder.bind_observer()}};

    CHECK(resident.post(UserInput{"", "text", "binding"}) == Enqueue::invalid);
    CHECK(resident.post(Barrier{"", true}) == Enqueue::invalid);
    CHECK(resident.post(Interrupt{Lease{"", TurnKind::chat, 1}}) == Enqueue::invalid);
    CHECK(resident.post(Interrupt{Lease{"t", TurnKind::chat, 0}}) == Enqueue::invalid);
    CHECK(port.pending() == 0);

    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "no l1"}});
    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::aborted);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);
    CHECK(resident.post(UserInput{"u3", "hello", "binding"}) == Enqueue::closed);
    CHECK(resident.post(Barrier{"quiesce", true}) == Enqueue::closed);
}

// A held barrier keeps queued input bounded: the queue limit is a real bound, not an
// artefact of the loop's progress.
void test_user_queue_bound() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{1, 4, 2}, {port.bind_effects(), recorder.bind_observer()}};

    CHECK(resident.post(Barrier{"maintenance", true}) == Enqueue::queued);
    CHECK(wait_until([&] { return !resident.snapshot().barriers.empty(); }));
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));
    CHECK(resident.post(UserInput{"u2", "hello", "binding"}) == Enqueue::full);
    CHECK(count_mark(recorder.marks(), Mark::reserved) == 0);

    CHECK(resident.post(Barrier{"maintenance", false}) == Enqueue::queued);
    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{1}});
    TAKE(port, Accept, accept);
    if (accept.finish) accept.finish(AcceptResult{Answer{TextRef{2}}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, Reply, reply);
    if (reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});
    TAKE(port, CloseTurn, finish_close);
    if (finish_close.finish) {
        finish_close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    }
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);
    CHECK(refused_with(recorder, Admission::barrier));
}

// One ordinary turn: ingress, tool batch, seal, answer reply, close.
void test_ordinary_turn() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    CHECK(open.input.opening.message_id == "u1");
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});

    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});

    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{11}});

    TAKE(port, Accept, accept);
    if (accept.finish) {
        accept.finish(AcceptResult{Batch{BatchRef{3}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}});
    }

    TAKE(port, Invoke, first_call);
    CHECK(first_call.input.batch.value == 3);
    CHECK(first_call.input.position.valid() && first_call.input.position.index == 0 && first_call.input.position.count == 2);
    CHECK(first_call.input.id.value == "c1");
    if (first_call.finish) first_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});

    TAKE(port, Invoke, second_call);
    CHECK(second_call.input.id.value == "c2");
    CHECK(second_call.input.position.valid() && second_call.input.position.index == 1 && second_call.input.position.sequence == 1);
    if (second_call.finish) second_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, false}});

    TAKE(port, SealRound, first_seal);
    CHECK(std::holds_alternative<BatchRef>(first_seal.input.round));
    if (first_seal.finish) first_seal.finish(Terminal<SealRound>{Point{Persistence::degraded}});

    TAKE(port, Preflight, second_preflight);
    if (second_preflight.finish) second_preflight.finish(PreflightResult{Prepared{}});

    TAKE(port, Generate, second_generate);
    if (second_generate.finish) second_generate.finish(Terminal<Generate>{DraftRef{12}});

    TAKE(port, Accept, second_accept);
    if (second_accept.finish) second_accept.finish(AcceptResult{Answer{TextRef{9}}});

    TAKE(port, SealRound, answer_seal);
    CHECK(std::holds_alternative<AnswerRound>(answer_seal.input.round));
    if (answer_seal.finish) answer_seal.finish(Terminal<SealRound>{Point{Persistence::saved}});

    TAKE(port, Reply, reply);
    CHECK(reply.input.text.value == 9);
    if (reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});

    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::completed);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    CHECK(wait_until([&] { return idle(resident); }));
    Drain const drain = resident.stop_and_join();
    CHECK(drain.clean);
    CHECK(drain.unresolved.empty());
    CHECK(!drain.terminal_close.has_value());

    std::vector<Mark> const marks = recorder.marks();
    CHECK(count_mark(marks, Mark::queued_user) == 1);
    CHECK(count_mark(marks, Mark::reserved) == 1);
    CHECK(count_mark(marks, Mark::effect_completed) == 13);
    CHECK(count_mark(marks, Mark::result_recorded) == 2);
    CHECK(count_mark(marks, Mark::batch_accepted) == 2);
    CHECK(count_mark(marks, Mark::local_reply_accepted) == 1);
    CHECK(count_mark(marks, Mark::safe_point) == 0);
    CHECK(count_mark(marks, Mark::effect_rejected) == 0);
    CHECK(count_mark(marks, Mark::point_degraded) == 1);
    CHECK(index_of(marks, Mark::queued_user) < index_of(marks, Mark::reserved));
    CHECK(index_of(marks, Mark::program_finished) < index_of(marks, Mark::released));
    CHECK(finished_exit(recorder) == ExitKind::completed);
}

// A stop before acceptance cancels the unaccepted generation and executes nothing.
void test_stop_before_accept() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);

    std::optional<Lease> const lease = reserved_lease(recorder);
    CHECK(lease.has_value());
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued);
    CHECK(wait_until([&] { return port.cancel_count() == 1; }));
    CHECK(port.cancelled_ticket().sequence == generate.ticket.sequence);

    if (generate.finish) {
        generate.finish(Terminal<Generate>{Fault{FaultKind::cancelled, Extent::not_applied, "cancelled"}});
    }
    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::interrupted);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    std::vector<Mark> const marks = recorder.marks();
    CHECK(count_mark(marks, Mark::batch_accepted) == 0);
    CHECK(count_mark(marks, Mark::result_recorded) == 0);
    CHECK(count_mark(marks, Mark::local_reply_accepted) == 0);
    CHECK(finished_exit(recorder) == ExitKind::interrupted);
}

// A stop after acceptance keeps batch authority: every call runs once, the round
// seals, then the turn closes without another model request.
void test_stop_after_accept() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{11}});
    TAKE(port, Accept, accept);
    if (accept.finish) {
        accept.finish(AcceptResult{Batch{BatchRef{3}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}});
    }

    TAKE(port, Invoke, first_call);
    CHECK(first_call.input.id.value == "c1");
    std::optional<Lease> const lease = reserved_lease(recorder);
    CHECK(lease.has_value());
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued);
    CHECK(wait_until([&] { return has_mark(recorder.marks(), Mark::stop_latched); }));
    if (first_call.finish) {
        first_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    }

    TAKE(port, Invoke, second_call);
    CHECK(second_call.input.id.value == "c2");
    if (second_call.finish) {
        second_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, true}});
    }
    TAKE(port, SealRound, seal);
    CHECK(std::holds_alternative<BatchRef>(seal.input.round));
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});

    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::interrupted);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    std::vector<Mark> const marks = recorder.marks();
    CHECK(count_mark(marks, Mark::result_recorded) == 2);
    CHECK(submitted_ops(recorder, TraceOp::generate) == 1); // no successor model request
    CHECK(submitted_ops(recorder, TraceOp::preflight) == 1);
    CHECK(count_mark(marks, Mark::local_reply_accepted) == 0);
    CHECK(count_mark(marks, Mark::stop_latched) == 1);
    CHECK(finished_exit(recorder) == ExitKind::interrupted);
    CHECK(index_of(marks, Mark::stop_latched) < index_of(marks, Mark::program_finished));
}

// Duplicate and stale identities neither publish nor release a successor.
void test_stale_receipts() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}}); // duplicated receipt

    CHECK(resident.post(Interrupt{Lease{"ghost", TurnKind::chat, 9}}) == Enqueue::queued);
    CHECK(wait_until([&] { return count_mark(recorder.marks(), Mark::stale) == 2; }));

    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) {
        generate.finish(Terminal<Generate>{Fault{FaultKind::transport, Extent::uncertain, "lost"}});
    }
    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::aborted);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));

    Drain const drain = resident.stop_and_join();
    CHECK(!drain.clean); // the uncertain model request stays reportable
    CHECK(drain.unresolved.size() == 1);
    CHECK(drain.unresolved.front().kind == FaultKind::transport);
    CHECK(drain.unresolved.front().extent == Extent::uncertain);
    CHECK(!drain.terminal_close.has_value());
}

// A barrier refuses admission without reserving, and its release admits normally.
void test_barrier_refusal() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(Barrier{"quiesce", true}) == Enqueue::queued);
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return refused_with(recorder, Admission::barrier); }));
    CHECK(!has_mark(recorder.marks(), Mark::reserved));
    CHECK(resident.snapshot().pending_users >= 1);

    CHECK(resident.post(Barrier{"quiesce", false}) == Enqueue::queued);
    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{5}});
    TAKE(port, Accept, accept);
    if (accept.finish) accept.finish(AcceptResult{Answer{TextRef{6}}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, Reply, reply);
    if (reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});
    TAKE(port, CloseTurn, close);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.snapshot().barriers.empty());
    CHECK(resident.stop_and_join().clean);
}

// A pending close fences admission after teardown and is retried only as memory cleanup.
void test_pending_close_fence() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{11}});
    TAKE(port, Accept, accept);
    if (accept.finish) accept.finish(AcceptResult{Answer{TextRef{12}}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, Reply, reply);
    if (reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});

    TAKE(port, CloseTurn, close);
    Ticket const original = close.ticket;
    if (close.finish) {
        close.finish(CloseReceipt{ClosePending{"flush failed"}, ClosePoint::degraded,
            CloseDiagnostic{FaultKind::closure_pending, "flush failed"}});
    }
    CHECK(wait_until([&] { return idle(resident) && resident.snapshot().other_work; }));

    std::vector<Mark> const marks = recorder.marks();
    CHECK(has_mark(marks, Mark::cleanup_pending));
    CHECK(has_mark(marks, Mark::released));
    CHECK(count_mark(marks, Mark::point_degraded) >= 1);

    CHECK(resident.post(UserInput{"u2", "again", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return refused_with(recorder, Admission::draining); }));

    Drain drain;
    std::thread stopper{[&] { drain = resident.stop_and_join(); }};
    TAKE(port, CloseTurn, retried);
    CHECK(retried.ticket.sequence == original.sequence);
    CHECK(retried.ticket.owner.generation == original.owner.generation);
    CHECK(retried.input.kind == ExitKind::completed);
    if (retried.finish) retried.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    stopper.join();
    CHECK(drain.clean);
    CHECK(!drain.terminal_close.has_value());
}

// An unconfirmed close is terminal for the session: no retry, no successor, fenced.
void test_unconfirmed_close_is_terminal() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{11}});
    TAKE(port, Accept, accept);
    if (accept.finish) accept.finish(AcceptResult{Answer{TextRef{12}}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, Reply, reply);
    if (reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});

    TAKE(port, CloseTurn, close);
    Ticket const original = close.ticket;
    if (close.finish) {
        close.finish(CloseReceipt{CloseUnconfirmed{"observation lost"}, ClosePoint::unconfirmed,
            CloseDiagnostic{FaultKind::transport, "observation lost"}});
    }
    CHECK(wait_until([&] { return idle(resident) && resident.snapshot().other_work; }));
    CHECK(has_mark(recorder.marks(), Mark::cleanup_pending));
    CHECK(count_mark(recorder.marks(), Mark::point_saved) == 2); // open and answer seal only

    CHECK(resident.post(UserInput{"u2", "again", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return refused_with(recorder, Admission::draining); }));

    Drain const drain = resident.stop_and_join();
    CHECK(!drain.clean);
    CHECK(drain.terminal_close.has_value());
    CHECK(drain.terminal_close->original.sequence == original.sequence);
    CHECK(!drain.terminal_close->memory.reason.empty());
    CHECK(drain.terminal_close->checkpoint == ClosePoint::unconfirmed);
    CHECK(port.pending() == 0); // no late close request was issued
}

// Queued users are folded as one ordered, acknowledged prefix at a running chat's
// round-2 preflight, and the preflight is recomputed once after the append.
void test_interjection_fold() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, first_preflight);
    if (first_preflight.finish) first_preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, first_generate);
    if (first_generate.finish) first_generate.finish(Terminal<Generate>{DraftRef{1}});
    TAKE(port, Accept, first_accept);
    if (first_accept.finish) {
        first_accept.finish(AcceptResult{Batch{BatchRef{4}, {CallId{"c1"}}, std::monostate{}}});
    }
    TAKE(port, Invoke, call);
    if (call.finish) call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});

    TAKE(port, Preflight, second_preflight);
    CHECK(resident.post(UserInput{"u2", "one", "binding"}) == Enqueue::queued);
    CHECK(resident.post(UserInput{"u3", "two", "binding"}) == Enqueue::queued);
    if (second_preflight.finish) second_preflight.finish(PreflightResult{Prepared{}});

    TAKE(port, Interject, interject);
    CHECK(interject.input.prefix.size() == 2);
    CHECK(interject.input.prefix[0].message_id == "u2");
    CHECK(interject.input.prefix[1].message_id == "u3");
    if (interject.finish) interject.finish(Terminal<Interject>{Merged{1}});
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));

    TAKE(port, Preflight, recomputed);
    if (recomputed.finish) recomputed.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, second_generate);
    if (second_generate.finish) second_generate.finish(Terminal<Generate>{DraftRef{2}});
    TAKE(port, Accept, second_accept);
    if (second_accept.finish) second_accept.finish(AcceptResult{Answer{TextRef{7}}});
    TAKE(port, SealRound, answer_seal);
    if (answer_seal.finish) answer_seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, Reply, reply);
    if (reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});
    TAKE(port, CloseTurn, close);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

    // The unacknowledged user stays queued and drains as its own turn.
    TAKE(port, Open, next_open);
    CHECK(next_open.input.opening.message_id == "u3");
    if (next_open.finish) {
        next_open.finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "abort"}});
    }
    TAKE(port, CloseTurn, next_close);
    if (next_close.finish) next_close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    CHECK(count_mark(recorder.marks(), Mark::reserved) == 2);
    CHECK(count_mark(recorder.marks(), Mark::safe_point) == 1);
    CHECK(submitted_ops(recorder, TraceOp::interject) == 1);
    CHECK(submitted_ops(recorder, TraceOp::preflight) == 3); // round 1, fold, recompute
}

// An interrupt that races an in-flight Accept is decided by its publication receipt:
// the published batch keeps authority, so its calls still run before the close.
void test_stop_during_accept() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{3}});

    TAKE(port, Accept, accept);
    std::optional<Lease> const lease = reserved_lease(recorder);
    CHECK(lease.has_value());
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued);
    if (accept.finish) {
        accept.finish(AcceptResult{Batch{BatchRef{5}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}});
    }

    TAKE(port, Invoke, first_call);
    if (first_call.finish) first_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    TAKE(port, Invoke, second_call);
    if (second_call.finish) second_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, true}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::interrupted);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    CHECK(port.cancel_count() == 0); // publication was outstanding: nothing to cancel yet
    CHECK(count_mark(recorder.marks(), Mark::stop_latched) == 1);
    CHECK(count_mark(recorder.marks(), Mark::result_recorded) == 2);
    CHECK(finished_exit(recorder) == ExitKind::interrupted);
}

// A normal stop is cooperative: an accepted batch still runs every authorized call
// once, seals its round, then closes without another model request.
void test_stop_and_join_finishes_accepted_batch() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{8}});
    TAKE(port, Accept, accept);
    if (accept.finish) {
        accept.finish(AcceptResult{Batch{BatchRef{6}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}});
    }
    TAKE(port, Invoke, first_call);
    CHECK(first_call.input.id.value == "c1");

    Drain drain;
    std::thread stopper{[&] { drain = resident.stop_and_join(); }};
    CHECK(wait_until([&] { return has_mark(recorder.marks(), Mark::stop_latched); }));
    if (first_call.finish) first_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});

    TAKE(port, Invoke, second_call);
    CHECK(second_call.input.id.value == "c2");
    if (second_call.finish) second_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, true}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::interrupted);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    stopper.join();

    CHECK(drain.clean);
    CHECK(count_mark(recorder.marks(), Mark::result_recorded) == 2);
    CHECK(count_mark(recorder.marks(), Mark::released) == 1);
    CHECK(finished_exit(recorder) == ExitKind::interrupted);
}

// A confirmed batch's continuing text is presented once, before its first call,
// and is never an outbox acceptance.
void test_mid_text_presentation() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{4}});
    TAKE(port, Accept, accept);
    if (accept.finish) {
        accept.finish(AcceptResult{Batch{BatchRef{9}, {CallId{"c1"}}, MidTextRef{21}}});
    }

    TAKE(port, PresentUpdate, present);
    CHECK(present.input.text.value == 21);
    if (present.finish) present.finish(Terminal<PresentUpdate>{UpdatePresented{}});

    TAKE(port, Invoke, call);
    CHECK(call.input.id.value == "c1");
    if (call.finish) call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});

    TAKE(port, Preflight, second_preflight);
    if (second_preflight.finish) second_preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, second_generate);
    if (second_generate.finish) second_generate.finish(Terminal<Generate>{DraftRef{5}});
    TAKE(port, Accept, second_accept);
    if (second_accept.finish) second_accept.finish(AcceptResult{Answer{TextRef{6}}});
    TAKE(port, SealRound, answer_seal);
    if (answer_seal.finish) answer_seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, Reply, reply);
    if (reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});
    TAKE(port, CloseTurn, close);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    std::vector<TraceOp> const expected{TraceOp::open, TraceOp::preflight, TraceOp::generate,
        TraceOp::accept, TraceOp::present_update, TraceOp::invoke, TraceOp::seal_round,
        TraceOp::preflight, TraceOp::generate, TraceOp::accept, TraceOp::seal_round,
        TraceOp::reply, TraceOp::close_turn};
    CHECK(submitted_sequence(recorder) == expected);
    CHECK(count_mark(recorder.marks(), Mark::local_reply_accepted) == 1);
}

// A normal stop never discards an accepted batch, so its continuing text still
// presents before the calls and the turn closes interrupted.
void test_mid_text_presentation_survives_stop() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, generate);
    if (generate.finish) generate.finish(Terminal<Generate>{DraftRef{7}});
    TAKE(port, Accept, accept);
    if (accept.finish) {
        accept.finish(AcceptResult{Batch{BatchRef{10}, {CallId{"c1"}}, MidTextRef{22}}});
    }

    std::optional<Lease> const lease = reserved_lease(recorder);
    CHECK(lease.has_value());
    if (lease) CHECK(resident.post(Interrupt{*lease}) == Enqueue::queued);
    CHECK(wait_until([&] { return has_mark(recorder.marks(), Mark::stop_latched); }));

    TAKE(port, PresentUpdate, present);
    CHECK(present.input.text.value == 22);
    if (present.finish) present.finish(Terminal<PresentUpdate>{UpdatePresented{}});
    TAKE(port, Invoke, call);
    if (call.finish) call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::interrupted);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    CHECK(submitted_ops(recorder, TraceOp::present_update) == 1);
    CHECK(count_mark(recorder.marks(), Mark::local_reply_accepted) == 0);
    CHECK(count_mark(recorder.marks(), Mark::result_recorded) == 1);
    CHECK(finished_exit(recorder) == ExitKind::interrupted);
}

// The slice never starts a substitute compaction policy.
void test_unsupported_compaction() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    TAKE(port, Open, open);
    if (open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, preflight);
    if (preflight.finish) preflight.finish(PreflightResult{NeedsCompaction{}});

    TAKE(port, CloseTurn, close);
    CHECK(close.input.kind == ExitKind::aborted);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::not_attempted, std::nullopt});
    CHECK(wait_until([&] { return idle(resident); }));
    CHECK(resident.stop_and_join().clean);

    CHECK(failed_with(recorder, FaultKind::unsupported));
    CHECK(count_mark(recorder.marks(), Mark::effect_completed) == 3); // open, preflight, close
    CHECK(port.pending() == 0);
}

// A reservation whose task cannot start rolls back without opening L1.
void test_open_rejection_rolls_back() {
    Port port;
    Recorder recorder;
    port.reject = Enqueue::full;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

    CHECK(wait_until([&] { return idle(resident) && has_mark(recorder.marks(), Mark::released); }));
    CHECK(has_mark(recorder.marks(), Mark::effect_rejected));
    CHECK(failed_with(recorder, FaultKind::unavailable));
    CHECK(finished_exit(recorder) == ExitKind::aborted); // rollback, not a started program
    CHECK(has_mark(recorder.marks(), Mark::released));
    CHECK(!has_mark(recorder.marks(), Mark::effect_submitted)); // nothing crossed the port
    CHECK(port.pending() == 0);

    Drain const drain = resident.stop_and_join();
    CHECK(drain.clean); // known not applied: nothing is left unknown
    CHECK(drain.unresolved.empty());
}

void test_background_runs_on_same_lease_and_does_not_fold_waiting_users() {
    Port port;
    Recorder recorder;
    BackgroundReceipts receipts;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(receipts.offer("", 5)) == Enqueue::invalid);
    CHECK(resident.post(receipts.offer("background", 0)) == Enqueue::invalid);
    CHECK(receipts.copy().empty());
    CHECK(resident.post(receipts.offer("background", 51)) == Enqueue::queued);
    TAKE(port, OpenBackground, open);
    CHECK(open.input.opening.turn_id == "background");
    CHECK(open.input.opening.reference == 51);
    CHECK(open.ticket.owner.kind == TurnKind::background);
    CHECK(receipts.copy().size() == 1);
    CHECK(std::holds_alternative<BackgroundAdmitted>(receipts.copy().front()));
    CHECK(resident.post(UserInput{"user", "hello", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));
    if (open.finish) open.finish(Terminal<OpenBackground>{Point{Persistence::saved}});
    TAKE(port, Preflight, first_preflight);
    if (first_preflight.finish) first_preflight.finish(PreflightResult{Prepared{}});
    TAKE(port, Generate, first_generate);
    if (first_generate.finish) first_generate.finish(Terminal<Generate>{DraftRef{1}});
    TAKE(port, Accept, first_accept);
    if (first_accept.finish) first_accept.finish(AcceptResult{Batch{BatchRef{2}, {CallId{"call"}}, std::monostate{}}});
    TAKE(port, Invoke, invoke);
    if (invoke.finish) invoke.finish(Terminal<Invoke>{RecordedResult{CallId{"call"}, true}});
    TAKE(port, SealRound, seal);
    if (seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, Preflight, second_preflight);
    if (second_preflight.finish) second_preflight.finish(PreflightResult{Prepared{}});
    // A background completion cannot absorb the waiting chat at a safe point.
    TAKE(port, Generate, second_generate);
    if (second_generate.finish) second_generate.finish(Terminal<Generate>{DraftRef{3}});
    TAKE(port, Accept, second_accept);
    if (second_accept.finish) second_accept.finish(AcceptResult{Answer{TextRef{4}}});
    TAKE(port, SealRound, answer_seal);
    if (answer_seal.finish) answer_seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
    TAKE(port, Reply, reply);
    if (reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"reply"}});
    TAKE(port, CloseTurn, close);
    CHECK(receipts.copy().size() == 1);
    CHECK(close.ticket.owner.generation == open.ticket.owner.generation);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    TAKE(port, Open, user_open);
    auto result = receipts.copy();
    CHECK(result.size() == 2);
    if (result.size() == 2) {
        auto const* ended = std::get_if<BackgroundEnded>(&result[1]);
        CHECK(ended && ended->owner.generation == open.ticket.owner.generation);
        CHECK(ended && ended->exit == ExitKind::completed && ended->close
            && ended->close->memory == MemoryStatus::closed && ended->close->checkpoint == ClosePoint::saved);
    }
    CHECK(user_open.ticket.owner.kind == TurnKind::chat);
    CHECK(user_open.input.opening.message_id == "user");
    CHECK(user_open.ticket.owner.generation > open.ticket.owner.generation);
    if (user_open.finish) user_open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, Preflight, user_preflight);
    std::thread stopper{[&] { (void)resident.stop_and_join(); }};
    CHECK(wait_until([&] { return port.cancel_count() == 1; }));
    if (user_preflight.finish) user_preflight.finish(Terminal<Preflight>{Fault{FaultKind::cancelled, Extent::not_applied, "stop"}});
    TAKE(port, CloseTurn, user_close);
    if (user_close.finish) user_close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    stopper.join();
    CHECK(submitted_ops(recorder, TraceOp::interject) == 0);
    CHECK(receipts.copy().size() == 2);
}

void test_background_offer_denied_by_queued_user_and_shutdown_returns_transferred_offer() {
    Port port;
    Recorder recorder;
    BackgroundReceipts held, refused;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(Barrier{"hold", true}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().barriers.count("hold") != 0; }));
    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool arrived = false, released = false;
    auto block_offer = [&](bool admit_user) {
        return BackgroundOffer{{"held", 1}, ::pal::native_v1::ReceiptSink<BackgroundReceipt>{[&, admit_user](BackgroundReceipt receipt) {
            held.record(std::move(receipt));
            // Test-only deterministic pause of the owner before the queued
            // events are reduced; real receipt sinks must never block.
            std::unique_lock lock{gate_mutex};
            arrived = true;
            gate_cv.notify_all();
            gate_cv.wait(lock, [&] { return released; });
            // Sync ingress is admitted by the serial owner. Queue this user
            // locally after the background offer was sent, before reducing
            // it. A producer waiting here would block the paused owner.
            if (admit_user)
                CHECK(resident.post(UserInput{"user", "hello", "binding"}) == Enqueue::queued);
        }}};
    };
    CHECK(resident.post(block_offer(true)) == Enqueue::queued);
    {
        std::unique_lock lock{gate_mutex};
        CHECK(gate_cv.wait_for(lock, 2s, [&] { return arrived; }));
    }
    CHECK(resident.post(Barrier{"hold", false}) == Enqueue::queued);
    CHECK(resident.post(refused.offer("background", 2)) == Enqueue::queued);
    {
        std::lock_guard lock{gate_mutex};
        released = true;
    }
    gate_cv.notify_all();
    TAKE(port, Open, user_open);
    auto result = refused.copy();
    CHECK(result.size() == 1);
    if (!result.empty()) {
        auto const* denial = std::get_if<BackgroundRefused>(&result.front());
        auto const* reason = denial ? std::get_if<Admission>(&denial->reason) : nullptr;
        CHECK(reason && *reason == Admission::user_priority);
    }
    CHECK(refused_with(recorder, Admission::user_priority));
    // Hold a second queued offer until shutdown begins, then require its
    // typed refusal rather than silent loss of ownership.
    {
        std::lock_guard lock{gate_mutex};
        arrived = released = false;
    }
    CHECK(resident.post(block_offer(false)) == Enqueue::queued);
    {
        std::unique_lock lock{gate_mutex};
        CHECK(gate_cv.wait_for(lock, 2s, [&] { return arrived; }));
    }
    BackgroundReceipts closing;
    CHECK(resident.post(closing.offer("closing", 3)) == Enqueue::queued);
    std::thread stopper{[&] { (void)resident.stop_and_join(); }};
    CHECK(wait_until([&] { return resident.post(Barrier{"probe", true}) == Enqueue::closed; }));
    {
        std::lock_guard lock{gate_mutex};
        released = true;
    }
    gate_cv.notify_all();
    CHECK(wait_until([&] { return closing.copy().size() == 1; }));
    auto closed = closing.copy();
    if (!closed.empty()) {
        auto const* denial = std::get_if<BackgroundRefused>(&closed.front());
        auto const* reason = denial ? std::get_if<BackgroundUnavailable>(&denial->reason) : nullptr;
        CHECK(reason && *reason == BackgroundUnavailable::closing);
    }
    if (user_open.finish) user_open.finish(Terminal<Open>{Point{Persistence::saved}});
    TAKE(port, CloseTurn, close);
    if (close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    stopper.join();
    CHECK(closing.copy().size() == 1);
}

void test_background_open_rejection_returns_joined_abort() {
    Port port;
    port.reject = Enqueue::full;
    Recorder recorder;
    BackgroundReceipts receipts;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(receipts.offer("background", 1)) == Enqueue::queued);
    CHECK(wait_until([&] { return receipts.copy().size() == 2; }));
    auto result = receipts.copy();
    if (result.size() == 2) {
        auto const* ended = std::get_if<BackgroundEnded>(&result[1]);
        CHECK(ended && ended->exit == ExitKind::aborted && !ended->close);
    }
    CHECK(resident.stop_and_join().clean);
}

void test_background_stale_reference_does_not_close_unopened_l1() {
    Port port;
    Recorder recorder;
    BackgroundReceipts receipts;
    Resident resident{Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(receipts.offer("background", 1)) == Enqueue::queued);
    TAKE(port, OpenBackground, open);
    if (open.finish) open.finish(Fault{FaultKind::stale, Extent::not_applied, "consumed reference"});
    CHECK(wait_until([&] { return receipts.copy().size() == 2; }));
    auto const result = receipts.copy();
    if (result.size() == 2) {
        auto const* ended = std::get_if<BackgroundEnded>(&result[1]);
        CHECK(ended && ended->exit == ExitKind::aborted && !ended->close);
    }
    CHECK(resident.stop_and_join().clean);
}

struct OwnerPort final {
private:
  ::pal::native_v1::ResidentSlot<::pal::native_v1::OwnerWorkPort, OwnerPort> work_slot_{this};
public:
  [[nodiscard]] auto bind_work() { return work_slot_.bind_work(); }
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<OwnerWork> pending;
    std::vector<std::uint64_t> events_discarded, timers_discarded;
    Enqueue submit_owner_work(OwnerWork work) noexcept {
        std::lock_guard lock{mutex};
        pending.push_back(std::move(work));
        changed.notify_all();
        return Enqueue::queued;
    }
    void discard_owner_event(OwnerEventRef event) noexcept {
        std::lock_guard lock{mutex};
        events_discarded.push_back(event.reference);
        changed.notify_all();
    }
    void discard_timer_callback(std::uint64_t reference) noexcept {
        std::lock_guard lock{mutex};
        timers_discarded.push_back(reference);
        changed.notify_all();
    }
    std::optional<OwnerWork> take() {
        std::unique_lock lock{mutex};
        if (!changed.wait_for(lock, 2s, [&] { return !pending.empty(); })) return std::nullopt;
        auto result = std::move(pending.front());
        pending.pop_front();
        return result;
    }
};

void test_owner_scan_joins_transferred_refs_on_shutdown() {
    Port port;
    Recorder recorder;
    OwnerPort owner;
    Resident resident{Limits{1, 2, 1}, {port.bind_effects(), recorder.bind_observer(), owner.bind_work()}};
    CHECK(resident.notify_sources());
    auto work = owner.take();
    auto* scan = work ? std::get_if<OwnerRequest<ScanSources>>(&*work) : nullptr;
    CHECK(scan && scan->input.capacity == 2);
    CHECK(resident.post_owner_event({3, OwnerEventKind::control}) == Enqueue::full);
    resident.request_stop();
    if (scan) scan->finish(OwnerEventBatch{{{1, OwnerEventKind::user}, {2, OwnerEventKind::ordinary}}, false, false});
    CHECK(resident.stop_and_join().clean);
    CHECK(owner.events_discarded == std::vector<std::uint64_t>({1, 2}));
    CHECK(owner.pending.empty());
}

void test_raw_owner_user_blocks_background_and_timer_withdrawal_joins() {
    Port port;
    Recorder recorder;
    OwnerPort owner;
    BackgroundReceipts background;
    Resident resident{Limits{2, 3, 1}, {port.bind_effects(), recorder.bind_observer(), owner.bind_work()}};
    CHECK(resident.post_owner_event({1, OwnerEventKind::user}) == Enqueue::queued);
    auto work = owner.take();
    auto* dispatch = work ? std::get_if<OwnerRequest<DispatchOwnerEvent>>(&*work) : nullptr;
    CHECK(dispatch && dispatch->input.event.reference == 1);
    CHECK(resident.post(background.offer("background", 1)) == Enqueue::queued);
    CHECK(wait_until([&] { return background.copy().size() == 1; }));
    auto receipts = background.copy();
    auto* refusal = receipts.empty() ? nullptr : std::get_if<BackgroundRefused>(&receipts.front());
    CHECK(refusal && std::holds_alternative<Admission>(refusal->reason)
        && std::get<Admission>(refusal->reason) == Admission::user_priority);
    std::atomic<bool> due{false};
    CHECK(resident.schedule_timer({1, 0, ::pal::native_v1::ReceiptSink<TimerReceipt>{[&](TimerReceipt receipt) {
        due.store(receipt.disposition == TimerDisposition::due);
    }}}) == Enqueue::queued);
    CHECK(wait_until([&] { return due.load(); }));
    CHECK(resident.cancel_timer(1));
    if (dispatch) dispatch->finish(OwnerDispatchResult{OwnerDispatchDisposition::settled, {{}, false, false}});
    {
        std::unique_lock lock{owner.mutex};
        CHECK(owner.changed.wait_for(lock, 2s, [&] { return owner.timers_discarded.size() == 1; }));
        CHECK(owner.pending.empty());
    }
    CHECK(resident.stop_and_join().clean);
}

void test_control_hold_is_exact_and_release_remains_available_during_stop() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{1, 2, 1}, {port.bind_effects(), recorder.bind_observer()}};
    std::atomic<bool> claimed{false};
    auto lease = ControlLease{1, ControlWorkKind::memory_maintenance};
    CHECK(resident.post(ControlOffer{lease, 0, ::pal::native_v1::ReceiptSink<ControlClaimReceipt>{[&](ControlClaimReceipt receipt) {
        claimed.store(std::holds_alternative<ControlClaimed>(receipt));
    }}}) == Enqueue::queued);
    CHECK(wait_until([&] { return claimed.load(); }));
    CHECK(resident.post(Barrier{"memory_maintenance", false}) == Enqueue::queued);
    CHECK(resident.post(UserInput{"waiting", "hello", "binding"}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().pending_users == 1; }));
    CHECK(resident.snapshot().control_hold.has_value());
    CHECK(resident.snapshot().barriers.count("memory_maintenance") == 1);
    resident.request_stop();
    std::atomic<bool> stale{false};
    CHECK(resident.release_control({ControlLease{1, ControlWorkKind::context_change},
        ::pal::native_v1::ReceiptSink<ControlReleaseDisposition>{[&](ControlReleaseDisposition result) { stale.store(result == ControlReleaseDisposition::stale); }}}) == Enqueue::queued);
    CHECK(wait_until([&] { return stale.load(); }));
    CHECK(resident.snapshot().control_hold.has_value());
    std::atomic<bool> released{false};
    CHECK(wait_until([&] { return resident.release_control({lease, ::pal::native_v1::ReceiptSink<ControlReleaseDisposition>{[&](ControlReleaseDisposition result) {
        released.store(result == ControlReleaseDisposition::released);
    }}}) == Enqueue::queued; }));
    CHECK(resident.stop_and_join().clean);
    CHECK(released.load());
    CHECK(!resident.snapshot().control_hold.has_value());
}

void test_lost_control_claim_receipt_fences_successors() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{1, 2, 1}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(ControlOffer{{1, ControlWorkKind::idle_operation}, 0, ::pal::native_v1::ReceiptSink<ControlClaimReceipt>{[](ControlClaimReceipt) {
        throw std::runtime_error("claim delivery lost");
    }}}) == Enqueue::queued);
    CHECK(wait_until([&] { return resident.snapshot().other_work; }));
    CHECK(!resident.snapshot().control_hold.has_value());
    BackgroundReceipts receipts;
    CHECK(resident.post(receipts.offer("background", 1)) == Enqueue::queued);
    CHECK(wait_until([&] { return receipts.copy().size() == 1; }));
    auto states = receipts.copy();
    auto const* refused = states.empty() ? nullptr : std::get_if<BackgroundRefused>(&states.front());
    CHECK(refused && std::holds_alternative<Admission>(refused->reason)
        && std::get<Admission>(refused->reason) == Admission::draining);
    CHECK(!resident.stop_and_join().clean);
}

void test_shutdown_rejected_close_does_not_require_another_event() {
    Port port;
    Recorder recorder;
    Resident resident{Limits{1, 2, 1}, {port.bind_effects(), recorder.bind_observer()}};
    CHECK(resident.post(UserInput{"opening", "hello", "binding"}) == Enqueue::queued);
    TAKE(port, Open, open);
    // The owner has disappeared after receiving Open. First stop observes
    // the outstanding effect; only its later fault creates close residue.
    resident.request_stop();
    CHECK(wait_until([&] { return port.cancel_count() == 1; }));
    port.reject = Enqueue::closed;
    if (open.finish) open.finish(Fault{FaultKind::transport, Extent::uncertain, "owner vanished"});
    auto const report = resident.stop_and_join();
    CHECK(!report.clean);
    CHECK(!report.unresolved.empty());
}

} // namespace

int main() {
    test_admission_table();
    test_invalid_limits();
    test_ingress_validation_and_capacity();
    test_user_queue_bound();
    test_ordinary_turn();
    test_stop_before_accept();
    test_stop_after_accept();
    test_stale_receipts();
    test_interjection_fold();
    test_stop_during_accept();
    test_stop_and_join_finishes_accepted_batch();
    test_mid_text_presentation();
    test_mid_text_presentation_survives_stop();
    test_barrier_refusal();
    test_pending_close_fence();
    test_unconfirmed_close_is_terminal();
    test_unsupported_compaction();
    test_open_rejection_rolls_back();
    test_background_runs_on_same_lease_and_does_not_fold_waiting_users();
    test_background_offer_denied_by_queued_user_and_shutdown_returns_transferred_offer();
    test_background_open_rejection_returns_joined_abort();
    test_background_stale_reference_does_not_close_unopened_l1();
    test_owner_scan_joins_transferred_refs_on_shutdown();
    test_raw_owner_user_blocks_background_and_timer_withdrawal_joins();
    test_control_hold_is_exact_and_release_remains_available_during_stop();
    test_lost_control_claim_receipt_fences_successors();
    test_shutdown_rejected_close_does_not_require_another_event();

    if (failures == 0) {
        std::printf("resident kernel developer tests: all checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "resident kernel developer tests: %d check(s) failed\n", failures);
    return 1;
}
