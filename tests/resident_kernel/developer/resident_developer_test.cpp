// Focused developer tests for the native resident kernel.
//
// The fake port stands in for the borrowed edge: it receives one owned effect at a
// time and the test settles it with an explicit typed terminal, so every assertion
// is about resident decisions rather than Python behaviour.

#include "pal_native/resident.hpp"
#include "../fixture_io.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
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

const fixture::Failures checks;

void check(bool ok, char const* expression, char const* file, int line) {
  if(ok) return;
  checks.report(std::string("CHECK failed ") + file + ":" + std::to_string(line) + ": " + expression + "\n");
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)

// Takes the next submitted effect and binds it to a typed request copy.
template <class Op, class Port> Request<Op> take_request(Port* port, char const* label, char const* file, int line) {
  auto value = port->take();
  auto* request = value ? std::get_if<Request<Op>>(&*value) : nullptr;
  check(request != nullptr, label, file, line);
  if(!request) std::abort();
  return *request;
}
#define TAKE(port, Op, var) auto var = take_request<Op>(&(port), "expected " #Op " request", __FILE__, __LINE__)

struct Recorder final {
private:
  ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, Recorder> observer_slot_{this};

public:
  [[nodiscard]] auto bind_observer() { return observer_slot_.bind_observer(); }
  void observe(Trace trace) noexcept { traces_.append(transfer::move(trace)); }
  std::vector<Trace> copy() const { return traces_.copy(); }
  std::size_t size() const { return traces_.size(); }
  std::vector<Mark> marks() const {
    auto events = copy();
    std::vector<Mark> marks;
    for(auto e = events.cbegin(); e != events.cend(); ++e)
      marks.push_back(std::visit([](auto event) { return std::decay_t<decltype(event)>::mark; }, e->observation));
    return marks;
  }

private:
  fixture::Journal<Trace> traces_;
};

struct BackgroundReceipts {
  fixture::Journal<BackgroundReceipt> receipts;
  void record(BackgroundReceipt receipt) noexcept { receipts.append(transfer::move(receipt)); }
  BackgroundOffer offer(std::string id, std::uint64_t ref) {
    return {{transfer::move(id), ref}, ReceiptSink<BackgroundReceipt>{[this](BackgroundReceipt receipt) noexcept { record(transfer::move(receipt)); }}};
  }
  std::vector<BackgroundReceipt> copy() const { return receipts.copy(); }
};
struct Port final {
private:
  ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, Port> effects_slot_{this};

public:
  [[nodiscard]] auto bind_effects() { return effects_slot_.bind_effects(); }
  Enqueue submit(Effect effect) noexcept {
    if(auto refusal = reject_once_.try_pop()) return refusal.steal();
    if(auto sticky = reject_always_.try_pop()) reject_ = sticky.steal();
    if(reject_ != Enqueue::queued) return reject_;
    queue_.submit(transfer::move(effect));
    return Enqueue::queued;
  }
  void cancel_generation(Ticket ticket) noexcept { cancelled_.append(transfer::move(ticket)); }
  void reject_once(Enqueue answer) {
    if(!reject_once_.try_emplace(answer)) std::abort();
  }
  void reject_all(Enqueue answer) {
    if(!reject_always_.try_emplace(answer)) std::abort();
  }
  std::optional<Effect> take(std::chrono::milliseconds timeout) { return queue_.take(timeout); }
  std::optional<Effect> take() { return take(2000ms); }
  std::size_t pending() { return queue_.pending(); }
  std::size_t cancel_count() const { return cancelled_.size(); }
  Ticket cancelled_ticket() const {
    auto tickets = cancelled_.copy();
    return tickets.empty() ? Ticket{} : tickets.front();
  }

private:
  fixture::Inbox<Effect> queue_;
  flux_foundry::spsc_queue<Enqueue, 2> reject_once_, reject_always_;
  Enqueue reject_ = Enqueue::queued;
  fixture::Journal<Ticket> cancelled_;
};

template <class Predicate> bool wait_until(Predicate predicate) { return fixture::wait(transfer::move(predicate), 2000ms); }

bool has_mark(std::vector<Mark> marks, Mark mark) {
  for(Mark candidate : marks) {
    if(candidate == mark) return true;
  }
  return false;
}

std::size_t count_mark(std::vector<Mark> marks, Mark mark) {
  std::size_t total = 0;
  for(Mark candidate : marks) {
    if(candidate == mark) ++total;
  }
  return total;
}

std::size_t index_of(std::vector<Mark> marks, Mark mark) {
  for(std::size_t index = 0; index < marks.size(); ++index) {
    if(marks[index] == mark) return index;
  }
  return marks.size();
}

std::optional<Lease> reserved_lease(Recorder const* recorder) {
  auto traces = recorder->copy();
  for(auto trace = traces.cbegin(); trace != traces.cend(); ++trace) {
    if(auto const* event = std::get_if<TraceEvent<Mark::reserved, Lease>>(&trace->observation)) {
      return Lease{event->subject.turn_id, event->subject.kind, event->subject.generation};
    }
  }
  return std::nullopt;
}

std::optional<ExitKind> finished_exit(Recorder const* recorder) {
  auto traces = recorder->copy();
  for(auto trace = traces.cbegin(); trace != traces.cend(); ++trace) {
    if(auto const* event = std::get_if<TraceEvent<Mark::program_finished, Lease, ExitKind>>(&trace->observation)) { return event->status; }
  }
  return std::nullopt;
}

bool refused_with(Recorder const* recorder, Admission reason) {
  auto traces = recorder->copy();
  for(auto trace = traces.cbegin(); trace != traces.cend(); ++trace) {
    if(auto const* event = std::get_if<TraceEvent<Mark::admission_refused, std::monostate, AdmissionDenied>>(&trace->observation)) {
      if(event->status.reason == reason) return true;
    }
  }
  return false;
}

bool failed_with(Recorder const* recorder, FaultKind kind) {
  auto traces = recorder->copy();
  for(auto trace = traces.cbegin(); trace != traces.cend(); ++trace) {
    if(auto const* event = std::get_if<TraceEvent<Mark::failure, TraceIdentity, FailureCode>>(&trace->observation)) {
      if(event->status.kind == kind) return true;
    }
  }
  return false;
}

bool idle(Resident* resident) { return std::holds_alternative<Idle>(resident->snapshot().phase); }

std::size_t submitted_ops(Recorder const* recorder, TraceOp op) {
  std::size_t total = 0;
  auto traces = recorder->copy();
  for(auto trace = traces.cbegin(); trace != traces.cend(); ++trace) {
    if(auto const* event = std::get_if<TraceEvent<Mark::effect_submitted, TraceEffect>>(&trace->observation)) {
      if(event->subject.op == op) ++total;
    }
  }
  return total;
}

std::vector<TraceOp> submitted_sequence(Recorder const* recorder) {
  std::vector<TraceOp> sequence;
  auto traces = recorder->copy();
  for(auto trace = traces.cbegin(); trace != traces.cend(); ++trace) {
    if(auto const* event = std::get_if<TraceEvent<Mark::effect_submitted, TraceEffect>>(&trace->observation)) { sequence.push_back(event->subject.op); }
  }
  return sequence;
}

// ---- admission() decision table ----
void test_admission_table() {
  View view;
  lease::access::make_rw(view.phase).assign(Idle{});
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
  lease::access::make_rw(view.phase).assign(Running{Lease{"t1", TurnKind::chat, 1}});
  CHECK(view.admission(TurnKind::chat) == Admission::running);

  lease::access::make_rw(view.phase).assign(Finalizing{Lease{"t1", TurnKind::chat, 1}});
  CHECK(view.admission(TurnKind::background) == Admission::finalizing);
}

void test_invalid_limits() {
  Port port;
  Recorder recorder;
  for(auto limits : {Limits{0, 4, 4}, Limits{4, 4, 0}}) {
    auto result = Resident::create(limits, {port.bind_effects(), recorder.bind_observer()});
    auto* error = std::get_if<ResidentCreateFailure>(&result);
    CHECK(error && error->code == ResidentCreateCode::invalid_limits);
  }
#if defined(__cpp_exceptions)
  // The legacy public constructor maps this same refusal to invalid_argument.
  bool threw = false;
  try {
    Resident resident{Limits{0, 4, 4}, {port.bind_effects(), recorder.bind_observer()}};
  } catch(std::invalid_argument const&) { threw = true; }
  CHECK(threw);
  threw = false;
  try {
    Resident resident{Limits{4, 4, 0}, {port.bind_effects(), recorder.bind_observer()}};
  } catch(std::invalid_argument const&) { threw = true; }
  CHECK(threw);
#endif
}

void test_ingress_validation_and_capacity() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 4, 2}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();

  CHECK(resident->post(UserInput{"", "text", "binding"}) == Enqueue::invalid);
  CHECK(resident->post(Barrier{"", true}) == Enqueue::invalid);
  CHECK(resident->post(Interrupt{Lease{"", TurnKind::chat, 1}}) == Enqueue::invalid);
  CHECK(resident->post(Interrupt{Lease{"t", TurnKind::chat, 0}}) == Enqueue::invalid);
  CHECK(port.pending() == 0);

  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "no l1"}});
  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::aborted);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);
  CHECK(resident->post(UserInput{"u3", "hello", "binding"}) == Enqueue::closed);
  CHECK(resident->post(Barrier{"quiesce", true}) == Enqueue::closed);
}

// A held barrier keeps queued input bounded: the queue limit is a real bound, not an
// artefact of the loop's progress.
void test_user_queue_bound() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{1, 4, 2}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();

  CHECK(resident->post(Barrier{"maintenance", true}) == Enqueue::queued);
  CHECK(wait_until([resident] { return !resident->snapshot().barriers.empty(); }));
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);
  CHECK(wait_until([resident] { return resident->snapshot().pending_users == 1; }));
  CHECK(resident->post(UserInput{"u2", "hello", "binding"}) == Enqueue::full);
  CHECK(count_mark(recorder.marks(), Mark::reserved) == 0);

  CHECK(resident->post(Barrier{"maintenance", false}) == Enqueue::queued);
  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{1}});
  TAKE(port, Accept, accept);
  if(accept.finish) accept.finish(AcceptResult{Answer{TextRef{2}}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, Reply, reply);
  if(reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});
  TAKE(port, CloseTurn, finish_close);
  if(finish_close.finish) { finish_close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt}); }
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);
  CHECK(refused_with(&recorder, Admission::barrier));
}

// One ordinary turn: ingress, tool batch, seal, answer reply, close.
void test_ordinary_turn() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  CHECK(open.input.opening.message_id == "u1");
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});

  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});

  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{11}});

  TAKE(port, Accept, accept);
  if(accept.finish) { accept.finish(AcceptResult{Batch{BatchRef{3}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}}); }

  TAKE(port, Invoke, first_call);
  CHECK(first_call.input.batch.value == 3);
  CHECK(first_call.input.position.valid() && first_call.input.position.index == 0 && first_call.input.position.count == 2);
  CHECK(first_call.input.id.value == "c1");
  if(first_call.finish) first_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});

  TAKE(port, Invoke, second_call);
  CHECK(second_call.input.id.value == "c2");
  CHECK(second_call.input.position.valid() && second_call.input.position.index == 1 && second_call.input.position.sequence == 1);
  if(second_call.finish) second_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, false}});

  TAKE(port, SealRound, first_seal);
  CHECK(std::holds_alternative<BatchRef>(first_seal.input.round));
  if(first_seal.finish) first_seal.finish(Terminal<SealRound>{Point{Persistence::degraded}});

  TAKE(port, Preflight, second_preflight);
  if(second_preflight.finish) second_preflight.finish(PreflightResult{Prepared{}});

  TAKE(port, Generate, second_generate);
  if(second_generate.finish) second_generate.finish(Terminal<Generate>{DraftRef{12}});

  TAKE(port, Accept, second_accept);
  if(second_accept.finish) second_accept.finish(AcceptResult{Answer{TextRef{9}}});

  TAKE(port, SealRound, answer_seal);
  CHECK(std::holds_alternative<AnswerRound>(answer_seal.input.round));
  if(answer_seal.finish) answer_seal.finish(Terminal<SealRound>{Point{Persistence::saved}});

  TAKE(port, Reply, reply);
  CHECK(reply.input.text.value == 9);
  if(reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});

  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::completed);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

  CHECK(wait_until([resident] { return idle(resident); }));
  Drain const drain = resident->stop_and_join();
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
  CHECK(finished_exit(&recorder) == ExitKind::completed);
}

// A stop before acceptance cancels the unaccepted generation and executes nothing.
void test_stop_before_accept() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);

  std::optional<Lease> const lease = reserved_lease(&recorder);
  CHECK(lease.has_value());
  if(lease) CHECK(resident->post(Interrupt{*lease}) == Enqueue::queued);
  CHECK(wait_until([port = &port] { return port->cancel_count() == 1; }));
  CHECK(port.cancelled_ticket().sequence == generate.ticket.sequence);

  if(generate.finish) { generate.finish(Terminal<Generate>{Fault{FaultKind::cancelled, Extent::not_applied, "cancelled"}}); }
  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::interrupted);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);

  std::vector<Mark> const marks = recorder.marks();
  CHECK(count_mark(marks, Mark::batch_accepted) == 0);
  CHECK(count_mark(marks, Mark::result_recorded) == 0);
  CHECK(count_mark(marks, Mark::local_reply_accepted) == 0);
  CHECK(finished_exit(&recorder) == ExitKind::interrupted);
}

// A stop after acceptance keeps batch authority: every call runs once, the round
// seals, then the turn closes without another model request.
void test_stop_after_accept() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{11}});
  TAKE(port, Accept, accept);
  if(accept.finish) { accept.finish(AcceptResult{Batch{BatchRef{3}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}}); }

  TAKE(port, Invoke, first_call);
  CHECK(first_call.input.id.value == "c1");
  std::optional<Lease> const lease = reserved_lease(&recorder);
  CHECK(lease.has_value());
  if(lease) CHECK(resident->post(Interrupt{*lease}) == Enqueue::queued);
  CHECK(wait_until([recorder = &recorder] { return has_mark(recorder->marks(), Mark::stop_latched); }));
  if(first_call.finish) { first_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}}); }

  TAKE(port, Invoke, second_call);
  CHECK(second_call.input.id.value == "c2");
  if(second_call.finish) { second_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, true}}); }
  TAKE(port, SealRound, seal);
  CHECK(std::holds_alternative<BatchRef>(seal.input.round));
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});

  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::interrupted);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);

  std::vector<Mark> const marks = recorder.marks();
  CHECK(count_mark(marks, Mark::result_recorded) == 2);
  CHECK(submitted_ops(&recorder, TraceOp::generate) == 1); // no successor model request
  CHECK(submitted_ops(&recorder, TraceOp::preflight) == 1);
  CHECK(count_mark(marks, Mark::local_reply_accepted) == 0);
  CHECK(count_mark(marks, Mark::stop_latched) == 1);
  CHECK(finished_exit(&recorder) == ExitKind::interrupted);
  CHECK(index_of(marks, Mark::stop_latched) < index_of(marks, Mark::program_finished));
}

// Duplicate and stale identities neither publish nor release a successor.
void test_stale_receipts() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}}); // duplicated receipt

  CHECK(resident->post(Interrupt{Lease{"ghost", TurnKind::chat, 9}}) == Enqueue::queued);
  CHECK(wait_until([recorder = &recorder] { return count_mark(recorder->marks(), Mark::stale) == 2; }));

  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) { generate.finish(Terminal<Generate>{Fault{FaultKind::transport, Extent::uncertain, "lost"}}); }
  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::aborted);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));

  Drain const drain = resident->stop_and_join();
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
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(Barrier{"quiesce", true}) == Enqueue::queued);
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);
  CHECK(wait_until([recorder = &recorder] { return refused_with(recorder, Admission::barrier); }));
  CHECK(!has_mark(recorder.marks(), Mark::reserved));
  CHECK(resident->snapshot().pending_users >= 1);

  CHECK(resident->post(Barrier{"quiesce", false}) == Enqueue::queued);
  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{5}});
  TAKE(port, Accept, accept);
  if(accept.finish) accept.finish(AcceptResult{Answer{TextRef{6}}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, Reply, reply);
  if(reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});
  TAKE(port, CloseTurn, close);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->snapshot().barriers.empty());
  CHECK(resident->stop_and_join().clean);
}

// A pending close fences admission after teardown and is retried only as memory cleanup.
void test_pending_close_fence() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{11}});
  TAKE(port, Accept, accept);
  if(accept.finish) accept.finish(AcceptResult{Answer{TextRef{12}}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, Reply, reply);
  if(reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});

  TAKE(port, CloseTurn, close);
  Ticket const original = close.ticket;
  if(close.finish) {
    close.finish(CloseReceipt{ClosePending{"flush failed"}, ClosePoint::degraded, CloseDiagnostic{FaultKind::closure_pending, "flush failed"}});
  }
  CHECK(wait_until([resident] { return idle(resident) && resident->snapshot().other_work; }));

  std::vector<Mark> const marks = recorder.marks();
  CHECK(has_mark(marks, Mark::cleanup_pending));
  CHECK(has_mark(marks, Mark::released));
  CHECK(count_mark(marks, Mark::point_degraded) >= 1);

  CHECK(resident->post(UserInput{"u2", "again", "binding"}) == Enqueue::queued);
  CHECK(wait_until([recorder = &recorder] { return refused_with(recorder, Admission::draining); }));

  Drain drain;
  fixture::Worker stopper(ff_static::bind_once([](auto output, Resident* instance) noexcept { output.assign(instance->stop_and_join()); },
                                               lease::access::make_rw<lease::access::shared>(drain), resident));
  TAKE(port, CloseTurn, retried);
  CHECK(retried.ticket.sequence == original.sequence);
  CHECK(retried.ticket.owner.generation == original.owner.generation);
  CHECK(retried.input.kind == ExitKind::completed);
  if(retried.finish) retried.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  stopper.join();
  CHECK(drain.clean);
  CHECK(!drain.terminal_close.has_value());
}

// An unconfirmed close is terminal for the session: no retry, no successor, fenced.
void test_unconfirmed_close_is_terminal() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{11}});
  TAKE(port, Accept, accept);
  if(accept.finish) accept.finish(AcceptResult{Answer{TextRef{12}}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, Reply, reply);
  if(reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});

  TAKE(port, CloseTurn, close);
  Ticket const original = close.ticket;
  if(close.finish) {
    close.finish(CloseReceipt{CloseUnconfirmed{"observation lost"}, ClosePoint::unconfirmed, CloseDiagnostic{FaultKind::transport, "observation lost"}});
  }
  CHECK(wait_until([resident] { return idle(resident) && resident->snapshot().other_work; }));
  CHECK(has_mark(recorder.marks(), Mark::cleanup_pending));
  CHECK(count_mark(recorder.marks(), Mark::point_saved) == 2); // open and answer seal only

  CHECK(resident->post(UserInput{"u2", "again", "binding"}) == Enqueue::queued);
  CHECK(wait_until([recorder = &recorder] { return refused_with(recorder, Admission::draining); }));

  Drain const drain = resident->stop_and_join();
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
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, first_preflight);
  if(first_preflight.finish) first_preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, first_generate);
  if(first_generate.finish) first_generate.finish(Terminal<Generate>{DraftRef{1}});
  TAKE(port, Accept, first_accept);
  if(first_accept.finish) { first_accept.finish(AcceptResult{Batch{BatchRef{4}, {CallId{"c1"}}, std::monostate{}}}); }
  TAKE(port, Invoke, call);
  if(call.finish) call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});

  TAKE(port, Preflight, second_preflight);
  CHECK(resident->post(UserInput{"u2", "one", "binding"}) == Enqueue::queued);
  CHECK(resident->post(UserInput{"u3", "two", "binding"}) == Enqueue::queued);
  if(second_preflight.finish) second_preflight.finish(PreflightResult{Prepared{}});

  TAKE(port, Interject, interject);
  CHECK(interject.input.prefix.size() == 2);
  CHECK(interject.input.prefix[0].message_id == "u2");
  CHECK(interject.input.prefix[1].message_id == "u3");
  if(interject.finish) interject.finish(Terminal<Interject>{Merged{1}});
  CHECK(wait_until([resident] { return resident->snapshot().pending_users == 1; }));

  TAKE(port, Preflight, recomputed);
  if(recomputed.finish) recomputed.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, second_generate);
  if(second_generate.finish) second_generate.finish(Terminal<Generate>{DraftRef{2}});
  TAKE(port, Accept, second_accept);
  if(second_accept.finish) second_accept.finish(AcceptResult{Answer{TextRef{7}}});
  TAKE(port, SealRound, answer_seal);
  if(answer_seal.finish) answer_seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, Reply, reply);
  if(reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});
  TAKE(port, CloseTurn, close);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});

  // The unacknowledged user stays queued and drains as its own turn.
  TAKE(port, Open, next_open);
  CHECK(next_open.input.opening.message_id == "u3");
  if(next_open.finish) { next_open.finish(Terminal<Open>{Fault{FaultKind::unavailable, Extent::not_applied, "abort"}}); }
  TAKE(port, CloseTurn, next_close);
  if(next_close.finish) next_close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);

  CHECK(count_mark(recorder.marks(), Mark::reserved) == 2);
  CHECK(count_mark(recorder.marks(), Mark::safe_point) == 1);
  CHECK(submitted_ops(&recorder, TraceOp::interject) == 1);
  CHECK(submitted_ops(&recorder, TraceOp::preflight) == 3); // round 1, fold, recompute
}

// An interrupt that races an in-flight Accept is decided by its publication receipt:
// the published batch keeps authority, so its calls still run before the close.
void test_stop_during_accept() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{3}});

  TAKE(port, Accept, accept);
  std::optional<Lease> const lease = reserved_lease(&recorder);
  CHECK(lease.has_value());
  if(lease) CHECK(resident->post(Interrupt{*lease}) == Enqueue::queued);
  if(accept.finish) { accept.finish(AcceptResult{Batch{BatchRef{5}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}}); }

  TAKE(port, Invoke, first_call);
  if(first_call.finish) first_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
  TAKE(port, Invoke, second_call);
  if(second_call.finish) second_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, true}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::interrupted);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);

  CHECK(port.cancel_count() == 0); // publication was outstanding: nothing to cancel yet
  CHECK(count_mark(recorder.marks(), Mark::stop_latched) == 1);
  CHECK(count_mark(recorder.marks(), Mark::result_recorded) == 2);
  CHECK(finished_exit(&recorder) == ExitKind::interrupted);
}

// A normal stop is cooperative: an accepted batch still runs every authorized call
// once, seals its round, then closes without another model request.
void test_stop_and_join_finishes_accepted_batch() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{8}});
  TAKE(port, Accept, accept);
  if(accept.finish) { accept.finish(AcceptResult{Batch{BatchRef{6}, {CallId{"c1"}, CallId{"c2"}}, std::monostate{}}}); }
  TAKE(port, Invoke, first_call);
  CHECK(first_call.input.id.value == "c1");

  Drain drain;
  fixture::Worker stopper(ff_static::bind_once([](auto output, Resident* instance) noexcept { output.assign(instance->stop_and_join()); },
                                               lease::access::make_rw<lease::access::shared>(drain), resident));
  CHECK(wait_until([recorder = &recorder] { return has_mark(recorder->marks(), Mark::stop_latched); }));
  if(first_call.finish) first_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});

  TAKE(port, Invoke, second_call);
  CHECK(second_call.input.id.value == "c2");
  if(second_call.finish) second_call.finish(Terminal<Invoke>{RecordedResult{CallId{"c2"}, true}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::interrupted);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  stopper.join();

  CHECK(drain.clean);
  CHECK(count_mark(recorder.marks(), Mark::result_recorded) == 2);
  CHECK(count_mark(recorder.marks(), Mark::released) == 1);
  CHECK(finished_exit(&recorder) == ExitKind::interrupted);
}

// A confirmed batch's continuing text is presented once, before its first call,
// and is never an outbox acceptance.
void test_mid_text_presentation() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{4}});
  TAKE(port, Accept, accept);
  if(accept.finish) { accept.finish(AcceptResult{Batch{BatchRef{9}, {CallId{"c1"}}, MidTextRef{21}}}); }

  TAKE(port, PresentUpdate, present);
  CHECK(present.input.text.value == 21);
  if(present.finish) present.finish(Terminal<PresentUpdate>{UpdatePresented{}});

  TAKE(port, Invoke, call);
  CHECK(call.input.id.value == "c1");
  if(call.finish) call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});

  TAKE(port, Preflight, second_preflight);
  if(second_preflight.finish) second_preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, second_generate);
  if(second_generate.finish) second_generate.finish(Terminal<Generate>{DraftRef{5}});
  TAKE(port, Accept, second_accept);
  if(second_accept.finish) second_accept.finish(AcceptResult{Answer{TextRef{6}}});
  TAKE(port, SealRound, answer_seal);
  if(answer_seal.finish) answer_seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, Reply, reply);
  if(reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"r1"}});
  TAKE(port, CloseTurn, close);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);

  std::vector<TraceOp> const expected{TraceOp::open,       TraceOp::preflight,  TraceOp::generate,  TraceOp::accept,   TraceOp::present_update,
                                      TraceOp::invoke,     TraceOp::seal_round, TraceOp::preflight, TraceOp::generate, TraceOp::accept,
                                      TraceOp::seal_round, TraceOp::reply,      TraceOp::close_turn};
  CHECK(submitted_sequence(&recorder) == expected);
  CHECK(count_mark(recorder.marks(), Mark::local_reply_accepted) == 1);
}

// A normal stop never discards an accepted batch, so its continuing text still
// presents before the calls and the turn closes interrupted.
void test_mid_text_presentation_survives_stop() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, generate);
  if(generate.finish) generate.finish(Terminal<Generate>{DraftRef{7}});
  TAKE(port, Accept, accept);
  if(accept.finish) { accept.finish(AcceptResult{Batch{BatchRef{10}, {CallId{"c1"}}, MidTextRef{22}}}); }

  std::optional<Lease> const lease = reserved_lease(&recorder);
  CHECK(lease.has_value());
  if(lease) CHECK(resident->post(Interrupt{*lease}) == Enqueue::queued);
  CHECK(wait_until([recorder = &recorder] { return has_mark(recorder->marks(), Mark::stop_latched); }));

  TAKE(port, PresentUpdate, present);
  CHECK(present.input.text.value == 22);
  if(present.finish) present.finish(Terminal<PresentUpdate>{UpdatePresented{}});
  TAKE(port, Invoke, call);
  if(call.finish) call.finish(Terminal<Invoke>{RecordedResult{CallId{"c1"}, true}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::interrupted);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);

  CHECK(submitted_ops(&recorder, TraceOp::present_update) == 1);
  CHECK(count_mark(recorder.marks(), Mark::local_reply_accepted) == 0);
  CHECK(count_mark(recorder.marks(), Mark::result_recorded) == 1);
  CHECK(finished_exit(&recorder) == ExitKind::interrupted);
}

// The slice never starts a substitute compaction policy.
void test_unsupported_compaction() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  TAKE(port, Open, open);
  if(open.finish) open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, preflight);
  if(preflight.finish) preflight.finish(PreflightResult{NeedsCompaction{}});

  TAKE(port, CloseTurn, close);
  CHECK(close.input.kind == ExitKind::aborted);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::not_attempted, std::nullopt});
  CHECK(wait_until([resident] { return idle(resident); }));
  CHECK(resident->stop_and_join().clean);

  CHECK(failed_with(&recorder, FaultKind::unsupported));
  CHECK(count_mark(recorder.marks(), Mark::effect_completed) == 3); // open, preflight, close
  CHECK(port.pending() == 0);
}

// A reservation whose task cannot start rolls back without opening L1.
void test_open_rejection_rolls_back() {
  Port port;
  Recorder recorder;
  port.reject_all(Enqueue::full);
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"u1", "hello", "binding"}) == Enqueue::queued);

  CHECK(wait_until([resident, recorder = &recorder] { return idle(resident) && has_mark(recorder->marks(), Mark::released); }));
  CHECK(has_mark(recorder.marks(), Mark::effect_rejected));
  CHECK(failed_with(&recorder, FaultKind::unavailable));
  CHECK(finished_exit(&recorder) == ExitKind::aborted); // rollback, not a started program
  CHECK(has_mark(recorder.marks(), Mark::released));
  CHECK(!has_mark(recorder.marks(), Mark::effect_submitted)); // nothing crossed the port
  CHECK(port.pending() == 0);

  Drain const drain = resident->stop_and_join();
  CHECK(drain.clean); // known not applied: nothing is left unknown
  CHECK(drain.unresolved.empty());
}

void test_background_runs_on_same_lease_and_does_not_fold_waiting_users() {
  Port port;
  Recorder recorder;
  BackgroundReceipts receipts;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(receipts.offer("", 5)) == Enqueue::invalid);
  CHECK(resident->post(receipts.offer("background", 0)) == Enqueue::invalid);
  CHECK(receipts.copy().empty());
  CHECK(resident->post(receipts.offer("background", 51)) == Enqueue::queued);
  TAKE(port, OpenBackground, open);
  CHECK(open.input.opening.turn_id == "background");
  CHECK(open.input.opening.reference == 51);
  CHECK(open.ticket.owner.kind == TurnKind::background);
  CHECK(receipts.copy().size() == 1);
  CHECK(std::holds_alternative<BackgroundAdmitted>(receipts.copy().front()));
  CHECK(resident->post(UserInput{"user", "hello", "binding"}) == Enqueue::queued);
  CHECK(wait_until([resident] { return resident->snapshot().pending_users == 1; }));
  if(open.finish) open.finish(Terminal<OpenBackground>{Point{Persistence::saved}});
  TAKE(port, Preflight, first_preflight);
  if(first_preflight.finish) first_preflight.finish(PreflightResult{Prepared{}});
  TAKE(port, Generate, first_generate);
  if(first_generate.finish) first_generate.finish(Terminal<Generate>{DraftRef{1}});
  TAKE(port, Accept, first_accept);
  if(first_accept.finish) first_accept.finish(AcceptResult{Batch{BatchRef{2}, {CallId{"call"}}, std::monostate{}}});
  TAKE(port, Invoke, invoke);
  if(invoke.finish) invoke.finish(Terminal<Invoke>{RecordedResult{CallId{"call"}, true}});
  TAKE(port, SealRound, seal);
  if(seal.finish) seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, Preflight, second_preflight);
  if(second_preflight.finish) second_preflight.finish(PreflightResult{Prepared{}});
  // A background completion cannot absorb the waiting chat at a safe point.
  TAKE(port, Generate, second_generate);
  if(second_generate.finish) second_generate.finish(Terminal<Generate>{DraftRef{3}});
  TAKE(port, Accept, second_accept);
  if(second_accept.finish) second_accept.finish(AcceptResult{Answer{TextRef{4}}});
  TAKE(port, SealRound, answer_seal);
  if(answer_seal.finish) answer_seal.finish(Terminal<SealRound>{Point{Persistence::saved}});
  TAKE(port, Reply, reply);
  if(reply.finish) reply.finish(Terminal<Reply>{OutboxAccepted{"reply"}});
  TAKE(port, CloseTurn, close);
  CHECK(receipts.copy().size() == 1);
  CHECK(close.ticket.owner.generation == open.ticket.owner.generation);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  TAKE(port, Open, user_open);
  auto result = receipts.copy();
  CHECK(result.size() == 2);
  if(result.size() == 2) {
    auto const* ended = std::get_if<BackgroundEnded>(&result[1]);
    CHECK(ended && ended->owner.generation == open.ticket.owner.generation);
    CHECK(ended && ended->exit == ExitKind::completed && ended->close && ended->close->memory == MemoryStatus::closed &&
          ended->close->checkpoint == ClosePoint::saved);
  }
  CHECK(user_open.ticket.owner.kind == TurnKind::chat);
  CHECK(user_open.input.opening.message_id == "user");
  CHECK(user_open.ticket.owner.generation > open.ticket.owner.generation);
  if(user_open.finish) user_open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, Preflight, user_preflight);
  fixture::Worker stopper([resident]() noexcept { (void)resident->stop_and_join(); });
  CHECK(wait_until([port = &port] { return port->cancel_count() == 1; }));
  if(user_preflight.finish) user_preflight.finish(Terminal<Preflight>{Fault{FaultKind::cancelled, Extent::not_applied, "stop"}});
  TAKE(port, CloseTurn, user_close);
  if(user_close.finish) user_close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  stopper.join();
  CHECK(submitted_ops(&recorder, TraceOp::interject) == 0);
  CHECK(receipts.copy().size() == 2);
}

void test_background_offer_denied_by_queued_user_and_shutdown_returns_transferred_offer() {
  Port port;
  Recorder recorder;
  BackgroundReceipts held, refused;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(Barrier{"hold", true}) == Enqueue::queued);
  CHECK(wait_until([resident] { return resident->snapshot().barriers.count("hold") != 0; }));
  fixture::Signal arrived, released;
  // Pause the owner only in this test. User admission happens on that
  // same owner after the driver has submitted the next background offer.
  auto block_offer = [held = &held, resident, arrived = &arrived, released = &released](bool admit_user) {
    return BackgroundOffer{{"held", 1}, ReceiptSink<BackgroundReceipt>{[held, resident, arrived, released, admit_user](BackgroundReceipt receipt) noexcept {
                             held->record(transfer::move(receipt));
                             arrived->notify();
                             if(!fixture::wait([released] { return released->sent(); }, 10s)) std::abort();
                             if(admit_user) CHECK(resident->post(UserInput{"user", "hello", "binding"}) == Enqueue::queued);
                           }}};
  };
  CHECK(resident->post(block_offer(true)) == Enqueue::queued);
  CHECK(wait_until([ready = &arrived] { return ready->sent(); }));
  CHECK(resident->post(Barrier{"hold", false}) == Enqueue::queued);
  CHECK(resident->post(refused.offer("background", 2)) == Enqueue::queued);
  released.notify();
  TAKE(port, Open, user_open);
  auto result = refused.copy();
  CHECK(result.size() == 1);
  if(!result.empty()) {
    auto const* denial = std::get_if<BackgroundRefused>(&result.front());
    auto const* reason = denial ? std::get_if<Admission>(&denial->reason) : nullptr;
    CHECK(reason && *reason == Admission::user_priority);
  }
  CHECK(refused_with(&recorder, Admission::user_priority));
  // Hold a second queued offer until shutdown begins, then require its
  // typed refusal rather than silent loss of ownership.
  arrived.reset();
  released.reset();
  CHECK(resident->post(block_offer(false)) == Enqueue::queued);
  CHECK(wait_until([ready = &arrived] { return ready->sent(); }));
  BackgroundReceipts closing;
  CHECK(resident->post(closing.offer("closing", 3)) == Enqueue::queued);
  fixture::Worker stopper([resident]() noexcept { (void)resident->stop_and_join(); });
  CHECK(wait_until([resident] { return resident->post(Barrier{"probe", true}) == Enqueue::closed; }));
  released.notify();
  CHECK(wait_until([closing = &closing] { return closing->copy().size() == 1; }));
  auto closed = closing.copy();
  if(!closed.empty()) {
    auto const* denial = std::get_if<BackgroundRefused>(&closed.front());
    auto const* reason = denial ? std::get_if<BackgroundUnavailable>(&denial->reason) : nullptr;
    CHECK(reason && *reason == BackgroundUnavailable::closing);
  }
  if(user_open.finish) user_open.finish(Terminal<Open>{Point{Persistence::saved}});
  TAKE(port, CloseTurn, close);
  if(close.finish) close.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
  stopper.join();
  CHECK(closing.copy().size() == 1);
}

void test_background_open_rejection_returns_joined_abort() {
  Port port;
  port.reject_all(Enqueue::full);
  Recorder recorder;
  BackgroundReceipts receipts;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(receipts.offer("background", 1)) == Enqueue::queued);
  CHECK(wait_until([receipts = &receipts] { return receipts->copy().size() == 2; }));
  auto result = receipts.copy();
  if(result.size() == 2) {
    auto const* ended = std::get_if<BackgroundEnded>(&result[1]);
    CHECK(ended && ended->exit == ExitKind::aborted && !ended->close);
  }
  CHECK(resident->stop_and_join().clean);
}

void test_background_stale_reference_does_not_close_unopened_l1() {
  Port port;
  Recorder recorder;
  BackgroundReceipts receipts;
  auto service = fixture::start(Limits{8, 8, 4}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(receipts.offer("background", 1)) == Enqueue::queued);
  TAKE(port, OpenBackground, open);
  if(open.finish) open.finish(Fault{FaultKind::stale, Extent::not_applied, "consumed reference"});
  CHECK(wait_until([receipts = &receipts] { return receipts->copy().size() == 2; }));
  auto const result = receipts.copy();
  if(result.size() == 2) {
    auto const* ended = std::get_if<BackgroundEnded>(&result[1]);
    CHECK(ended && ended->exit == ExitKind::aborted && !ended->close);
  }
  CHECK(resident->stop_and_join().clean);
}

struct OwnerPort final {
private:
  ::pal::native_v1::ResidentSlot<::pal::native_v1::OwnerWorkPort, OwnerPort> work_slot_{this};

public:
  [[nodiscard]] auto bind_work() { return work_slot_.bind_work(); }
  fixture::Inbox<OwnerWork> pending;
  fixture::Journal<std::uint64_t> events_discarded, timers_discarded;
  Enqueue submit_owner_work(OwnerWork work) noexcept {
    pending.submit(transfer::move(work));
    return Enqueue::queued;
  }
  void discard_owner_event(OwnerEventRef event) noexcept { events_discarded.append(event.reference); }
  void discard_timer_callback(std::uint64_t ref) noexcept { timers_discarded.append(ref); }
  std::optional<OwnerWork> take() { return pending.take(2s); }
};

void test_owner_scan_joins_transferred_refs_on_shutdown() {
  Port port;
  Recorder recorder;
  OwnerPort owner;
  auto service = fixture::start(Limits{1, 2, 1}, {port.bind_effects(), recorder.bind_observer(), owner.bind_work()});
  auto* resident = service.get();
  CHECK(resident->notify_sources());
  auto work = owner.take();
  auto* scan = work ? std::get_if<OwnerRequest<ScanSources>>(&*work) : nullptr;
  CHECK(scan && scan->input.capacity == 2);
  CHECK(resident->post_owner_event({3, OwnerEventKind::control}) == Enqueue::full);
  resident->request_stop();
  if(scan) scan->finish(OwnerEventBatch{{{1, OwnerEventKind::user}, {2, OwnerEventKind::ordinary}}, false, false});
  CHECK(resident->stop_and_join().clean);
  CHECK(owner.events_discarded.copy() == std::vector<std::uint64_t>({1, 2}));
  CHECK(owner.pending.pending() == 0);
}

void test_raw_owner_user_blocks_background_and_timer_withdrawal_joins() {
  Port port;
  Recorder recorder;
  OwnerPort owner;
  BackgroundReceipts background;
  auto service = fixture::start(Limits{2, 3, 1}, {port.bind_effects(), recorder.bind_observer(), owner.bind_work()});
  auto* resident = service.get();
  CHECK(resident->post_owner_event({1, OwnerEventKind::user}) == Enqueue::queued);
  auto work = owner.take();
  auto* dispatch = work ? std::get_if<OwnerRequest<DispatchOwnerEvent>>(&*work) : nullptr;
  CHECK(dispatch && dispatch->input.event.reference == 1);
  CHECK(resident->post(background.offer("background", 1)) == Enqueue::queued);
  CHECK(wait_until([background = &background] { return background->copy().size() == 1; }));
  auto receipts = background.copy();
  auto* refusal = receipts.empty() ? nullptr : std::get_if<BackgroundRefused>(&receipts.front());
  CHECK(refusal && std::holds_alternative<Admission>(refusal->reason) && std::get<Admission>(refusal->reason) == Admission::user_priority);
  fixture::Signal due;
  CHECK(resident->schedule_timer({1, 0, ::pal::native_v1::ReceiptSink<TimerReceipt>{[result_signal = &due](TimerReceipt receipt) noexcept {
                                    CHECK(receipt.disposition == TimerDisposition::due);
                                    if(receipt.disposition == TimerDisposition::due) CHECK(result_signal->try_notify());
                                  }}}) == Enqueue::queued);
  CHECK(wait_until([due = &due] { return due->sent(); }));
  CHECK(resident->cancel_timer(1));
  if(dispatch) dispatch->finish(OwnerDispatchResult{OwnerDispatchDisposition::settled, {{}, false, false}});
  {
    CHECK(wait_until([owner = &owner] { return owner->timers_discarded.size() == 1; }));
    CHECK(owner.pending.pending() == 0);
  }
  CHECK(resident->stop_and_join().clean);
}

void test_control_hold_is_exact_and_release_remains_available_during_stop() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{1, 2, 1}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  fixture::Signal claimed;
  auto lease = ControlLease{1, ControlWorkKind::memory_maintenance};
  CHECK(resident->post(
            ControlOffer{lease, 0, ::pal::native_v1::ReceiptSink<ControlClaimReceipt>{[result_signal = &claimed](ControlClaimReceipt receipt) noexcept {
                           CHECK(std::holds_alternative<ControlClaimed>(receipt));
                           if(std::holds_alternative<ControlClaimed>(receipt)) CHECK(result_signal->try_notify());
                         }}}) == Enqueue::queued);
  CHECK(wait_until([claimed = &claimed] { return claimed->sent(); }));
  CHECK(resident->post(Barrier{"memory_maintenance", false}) == Enqueue::queued);
  CHECK(resident->post(UserInput{"waiting", "hello", "binding"}) == Enqueue::queued);
  CHECK(wait_until([resident] { return resident->snapshot().pending_users == 1; }));
  CHECK(resident->snapshot().control_hold.has_value());
  CHECK(resident->snapshot().barriers.count("memory_maintenance") == 1);
  resident->request_stop();
  fixture::Signal stale;
  CHECK(resident->release_control({ControlLease{1, ControlWorkKind::context_change}, ::pal::native_v1::ReceiptSink<ControlReleaseDisposition>{
                                                                                         [result_signal = &stale](ControlReleaseDisposition result) noexcept {
                                                                                           CHECK(result == ControlReleaseDisposition::stale);
                                                                                           if(result == ControlReleaseDisposition::stale)
                                                                                             CHECK(result_signal->try_notify());
                                                                                         }}}) == Enqueue::queued);
  CHECK(wait_until([stale = &stale] { return stale->sent(); }));
  CHECK(resident->snapshot().control_hold.has_value());
  fixture::Signal released;
  CHECK(wait_until([resident, lease, notify = &released] {
    return resident->release_control(
               {lease, ::pal::native_v1::ReceiptSink<ControlReleaseDisposition>{[result_signal = notify](ControlReleaseDisposition result) noexcept {
                  CHECK(result == ControlReleaseDisposition::released);
                  if(result == ControlReleaseDisposition::released) CHECK(result_signal->try_notify());
                }}}) == Enqueue::queued;
  }));
  CHECK(resident->stop_and_join().clean);
  CHECK(released.sent());
  CHECK(!resident->snapshot().control_hold.has_value());
}

template <class Receiver> void lost_control_receipt(Receiver reject) {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{1, 2, 1}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(ControlOffer{{1, ControlWorkKind::idle_operation}, 0, ReceiptSink<ControlClaimReceipt>{transfer::move(reject)}}) == Enqueue::queued);
  CHECK(wait_until([resident] { return resident->snapshot().other_work; }));
  CHECK(!resident->snapshot().control_hold.has_value());
  BackgroundReceipts receipts;
  CHECK(resident->post(receipts.offer("background", 1)) == Enqueue::queued);
  CHECK(wait_until([receipts = &receipts] { return receipts->copy().size() == 1; }));
  auto states = receipts.copy();
  auto const* refused = states.empty() ? nullptr : std::get_if<BackgroundRefused>(&states.front());
  CHECK(refused && std::holds_alternative<Admission>(refused->reason) && std::get<Admission>(refused->reason) == Admission::draining);
  CHECK(!resident->stop_and_join().clean);
}

void test_lost_control_claim_receipt_fences_successors() {
  lost_control_receipt([](ControlClaimReceipt) noexcept { return ReceiptDelivery::refused; });
#if defined(__cpp_exceptions)
  // Legacy adapters must translate a thrown callback into the same failure.
  lost_control_receipt([](ControlClaimReceipt) { throw std::runtime_error("claim delivery lost"); });
#endif
}
void test_shutdown_rejected_close_does_not_require_another_event() {
  Port port;
  Recorder recorder;
  auto service = fixture::start(Limits{1, 2, 1}, {port.bind_effects(), recorder.bind_observer()});
  auto* resident = service.get();
  CHECK(resident->post(UserInput{"opening", "hello", "binding"}) == Enqueue::queued);
  TAKE(port, Open, open);
  // The owner has disappeared after receiving Open. First stop observes
  // the outstanding effect; only its later fault creates close residue.
  resident->request_stop();
  CHECK(wait_until([port = &port] { return port->cancel_count() == 1; }));
  port.reject_all(Enqueue::closed);
  if(open.finish) open.finish(Fault{FaultKind::transport, Extent::uncertain, "owner vanished"});
  auto const report = resident->stop_and_join();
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

  auto failures = checks.finish();
  if(failures == 0) {
    std::puts("resident kernel developer tests: all checks passed");
    return 0;
  }
  std::fputs((std::string("resident kernel developer tests: ") + std::to_string(failures) + " check(s) failed\n").c_str(), stderr);
  return 1;
}
