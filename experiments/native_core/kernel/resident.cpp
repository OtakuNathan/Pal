// Native resident kernel: one owner loop, bounded queues, phase reducer and the
// turn program for a joined resident session.
//
// The deployed composition runs this reduction on the Flux Foundry/libuv executor
// and renders the phase relation from the Jacquard spec. The public header
// (pal_native/resident.hpp) names no executor type, so the same single-owner
// reduction is kept here with the standard library and no extra dependency: the
// loop thread below is the only writer of turn state, exactly as the FF task is.
// The phase relation mirrors src/pal/core/scheduling.py (PHASE_TRANSITIONS), the
// checked production table; keep both in step.

#include "pal_native/resident.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace pal::native_v1 {

namespace {

using PreflightResult = std::variant<Prepared, NeedsCompaction>;
using AcceptResult = std::variant<Batch, Answer>;

ObservedPhase observed_phase(Phase const& phase) {
    return std::visit([](auto const& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, Idle>) {
            return ObservedPhase::idle;
        } else if constexpr (std::is_same_v<T, Running>) {
            return ObservedPhase::running;
        } else {
            return ObservedPhase::finalizing;
        }
    }, phase);
}

// PHASE_TRANSITIONS of src/pal/core/scheduling.py; the generated TLA+ relation is
// rendered from that table, so a change here belongs there too.
std::optional<ObservedPhase> transition(ObservedPhase from, Reduction event) {
    switch (from) {
    case ObservedPhase::idle:
        if (event == Reduction::admit) return ObservedPhase::running;
        return std::nullopt;
    case ObservedPhase::running:
        if (event == Reduction::program_finished || event == Reduction::cancel) {
            return ObservedPhase::finalizing;
        }
        return std::nullopt;
    case ObservedPhase::finalizing:
        if (event == Reduction::program_finished || event == Reduction::cancel) {
            return ObservedPhase::finalizing;
        }
        if (event == Reduction::task_finished) return ObservedPhase::idle;
        return std::nullopt;
    }
    return std::nullopt;
}

bool same_lease(Lease const& left, Lease const& right) {
    return left.generation == right.generation && left.kind == right.kind
        && left.turn_id == right.turn_id;
}

bool same_ticket(Ticket const& left, Ticket const& right) {
    return left.sequence == right.sequence && same_lease(left.owner, right.owner);
}

char const* admission_name(Admission reason) {
    switch (reason) {
    case Admission::eligible: return "eligible";
    case Admission::barrier: return "barrier";
    case Admission::running: return "running";
    case Admission::finalizing: return "finalizing";
    case Admission::draining: return "draining";
    case Admission::user_priority: return "user_priority";
    }
    return "unknown";
}

char const* op_name(TraceOp op) {
    switch (op) {
    case TraceOp::open: return "open";
    case TraceOp::preflight: return "preflight";
    case TraceOp::interject: return "interject";
    case TraceOp::generate: return "generate";
    case TraceOp::accept: return "accept";
    case TraceOp::invoke: return "invoke";
    case TraceOp::seal_round: return "seal_round";
    case TraceOp::reply: return "reply";
    case TraceOp::close_turn: return "close_turn";
    case TraceOp::present_update: return "present_update";
    }
    return "unknown";
}

char const* fault_name(FaultKind kind) {
    switch (kind) {
    case FaultKind::schema: return "schema";
    case FaultKind::stale: return "stale";
    case FaultKind::unavailable: return "unavailable";
    case FaultKind::revoked: return "revoked";
    case FaultKind::cancelled: return "cancelled";
    case FaultKind::outbox_rejected: return "outbox_rejected";
    case FaultKind::closure_pending: return "closure_pending";
    case FaultKind::transport: return "transport";
    case FaultKind::unsupported: return "unsupported";
    }
    return "unknown";
}

// An enqueue rejection means the call never crossed the boundary: known not applied.
FaultKind rejected_kind(Enqueue result) {
    switch (result) {
    case Enqueue::full: return FaultKind::unavailable;
    case Enqueue::closed: return FaultKind::cancelled;
    case Enqueue::invalid: return FaultKind::schema;
    case Enqueue::queued: break;
    }
    return FaultKind::unavailable;
}

MemoryStatus memory_status(std::variant<MemoryClosed, ClosePending, CloseUnconfirmed> const& memory) {
    if (std::holds_alternative<MemoryClosed>(memory)) return MemoryStatus::closed;
    if (std::holds_alternative<ClosePending>(memory)) return MemoryStatus::pending;
    return MemoryStatus::unconfirmed;
}

} // namespace

Admission admission(View const& view, TurnKind kind) {
    // Same priority as scheduling.admission_reason: barriers, phase, draining
    // work, then queued users ahead of background.
    if (!view.barriers.empty()) return Admission::barrier;
    switch (observed_phase(view.phase)) {
    case ObservedPhase::running: return Admission::running;
    case ObservedPhase::finalizing: return Admission::finalizing;
    case ObservedPhase::idle: break;
    }
    if (view.other_work) return Admission::draining;
    if (kind != TurnKind::chat && view.pending_users > 0) return Admission::user_priority;
    return Admission::eligible;
}

class Resident::State {
public:
    State(Limits limits, EffectPort& port, Observer& observer)
        : limits_(limits), port_(port), observer_(observer) {
        if (limits_.queued_users == 0 || limits_.queued_events == 0
            || limits_.outstanding_effects == 0) {
            throw std::invalid_argument("resident limits must be positive and finite");
        }
    }

    ~State() { (void)join(); }

    void start() { worker_ = std::thread([this] { run(); }); }

    Enqueue post(Event event) {
        if (!valid(event)) return Enqueue::invalid;
        std::lock_guard<std::mutex> lock{mu_};
        if (closing_) return Enqueue::closed;
        if (queued_events_ >= limits_.queued_events) return Enqueue::full;
        if (std::holds_alternative<UserInput>(event)) {
            if (users_.size() + queued_user_inputs_ >= limits_.queued_users) return Enqueue::full;
            ++queued_user_inputs_;
        }
        work_.push_back(std::move(event));
        ++queued_events_;
        cv_.notify_one();
        return Enqueue::queued;
    }

    View view() const {
        std::lock_guard<std::mutex> lock{mu_};
        return view_cache_;
    }

    // Idempotent quiescence: stop ingress, finish or abort the owned turn, join the
    // loop and report what stayed unresolved.
    Drain join() {
        {
            std::lock_guard<std::mutex> lock{mu_};
            closing_ = true;
            shutdown_tick_ = true;
            cv_.notify_all();
        }
        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id()) return drain();
            worker_.join();
        }
        std::lock_guard<std::mutex> lock{mu_};
        retired_ = true; // no later callback may mutate a joined session
        return drain();
    }

private:
    struct Outstanding {
        Ticket ticket;
        TraceOp op;
        bool cancel_requested = false;
    };

    // A recognised close obligation: known unclosed memory, retained under its
    // original ticket so a bounded retry is memory cleanup only.
    struct PendingClose {
        Ticket original;
        ExitKind kind;
        std::string reason;
        ClosePoint point = ClosePoint::not_attempted;
    };

    struct Completion {
        Ticket ticket;
        TraceOp op;
        std::optional<Fault> fault;
        std::variant<std::monostate, Point, PreflightResult, Merged, DraftRef, AcceptResult,
            RecordedResult, OutboxAccepted, CloseReceipt, UpdatePresented> value;
    };

    // One step of the turn program: the stage names the effect to issue next.
    // present_update is the confirmed batch's continuing text before its first call;
    // reply is terminal only.
    enum class Stage { open, preflight, interject, generate, accept, present_update, invoke, seal, reply, close };

    struct Program {
        Lease lease;
        UserInput opening;
        std::uint64_t round = 1;
        Stage stage = Stage::open;
        bool published = false;     // Accept confirmed: the contribution is canonical L1
        bool stop_latched = false;
        bool stop_pending = false;  // interrupt observed while a pre-accept effect was in flight
        bool injected = false;      // one bounded interjection fold per round
        bool sealing_answer = false;
        bool closing = false;
        DraftRef draft{};
        Batch batch{};
        std::size_t next_call = 0;
        MidTextRef mid_text{};
        TextRef final_text{};
        ExitKind exit = ExitKind::completed;
        std::string exit_reason;
    };

    // ---- ingress and completion capacity (shared with post/join) ----
    mutable std::mutex mu_;
    std::condition_variable cv_;
    // One arrival-ordered queue: events and effect receipts are reduced in the order
    // they became ready, so a receipt never overtakes an earlier event.
    std::deque<std::variant<Event, Completion>> work_;
    std::deque<UserInput> users_;
    std::size_t queued_events_ = 0;
    std::size_t queued_user_inputs_ = 0;
    View view_cache_{};
    // Written by join() under mu_ and read by the owner loop after it releases the
    // lock, so it carries its own synchronisation: publishing it unlocked would race.
    std::atomic<bool> closing_{false};
    bool shutdown_tick_ = false;
    bool retired_ = false;

    Limits const limits_;
    EffectPort& port_;
    Observer& observer_;
    std::thread worker_;

    // ---- owner-loop state: written only by run() ----
    Phase phase_ = Idle{};
    std::uint64_t generation_ = 0;
    std::uint64_t next_sequence_ = 1;
    std::set<std::string> barriers_;
    std::optional<Outstanding> outstanding_;
    std::optional<PendingClose> pending_close_;
    std::optional<UnconfirmedCloseResidue> fence_;
    std::vector<Fault> unresolved_;
    bool close_retry_done_ = false;
    std::optional<Program> program_;

    // ---- validation ----
    static bool valid(Event const& event) {
        return std::visit([](auto const& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, UserInput>) {
                return !value.message_id.empty();
            } else if constexpr (std::is_same_v<T, Barrier>) {
                return !value.name.empty();
            } else {
                return !value.owner.turn_id.empty() && value.owner.generation != 0;
            }
        }, event);
    }

    // ---- observation ----
    template<Mark M, class Subject, class Status>
    void emit(TraceEvent<M, Subject, Status> event, std::optional<std::uint64_t> round,
        std::string detail = {}) {
        observer_.observe(Trace{TraceObservation{std::move(event)}, round, std::move(detail)});
    }

    std::optional<std::uint64_t> round_for(TraceOp op) const {
        if (!program_) return std::nullopt;
        if (op == TraceOp::open || op == TraceOp::close_turn) return std::nullopt;
        return program_->round;
    }

    void emit_queued(std::string const& message_id) {
        emit(TraceEvent<Mark::queued_user, std::monostate, std::string>{
            std::monostate{}, message_id}, std::nullopt);
    }

    void emit_reserved(Lease const& lease) {
        emit(TraceEvent<Mark::reserved, Lease>{lease, std::monostate{}}, std::nullopt);
    }

    void emit_refused(Admission reason) {
        // The blocker is never the subject of the refusal.
        emit(TraceEvent<Mark::admission_refused, std::monostate, AdmissionDenied>{
            std::monostate{}, AdmissionDenied{TurnKind::chat, reason}}, std::nullopt,
            admission_name(reason));
    }

    void emit_submitted(Ticket const& ticket, TraceOp op) {
        emit(TraceEvent<Mark::effect_submitted, TraceEffect>{TraceEffect{ticket, op}, std::monostate{}},
            round_for(op));
    }

    void emit_rejected(Ticket const& ticket, TraceOp op, Enqueue result) {
        emit(TraceEvent<Mark::effect_rejected, TraceEffect, Enqueue>{TraceEffect{ticket, op}, result},
            round_for(op), std::string(op_name(op)) + " rejected at submit");
    }

    void emit_completed(Ticket const& ticket, TraceOp op, CompletionCode code) {
        emit(TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
            TraceEffect{ticket, op}, std::move(code)}, round_for(op));
    }

    void emit_failure(TraceIdentity identity, FaultKind kind, Extent extent,
        std::optional<std::uint64_t> round, std::string detail) {
        emit(TraceEvent<Mark::failure, TraceIdentity, FailureCode>{
            std::move(identity), FailureCode{kind, extent}}, round, std::move(detail));
    }

    void emit_point(Ticket const& ticket, TraceOp op, Persistence persistence) {
        if (persistence == Persistence::saved) {
            emit(TraceEvent<Mark::point_saved, TraceEffect>{TraceEffect{ticket, op}, std::monostate{}},
                round_for(op));
        } else {
            emit(TraceEvent<Mark::point_degraded, TraceEffect>{TraceEffect{ticket, op}, std::monostate{}},
                round_for(op));
        }
    }

    void emit_stale(TraceIdentity presented, Reduction attempted, TraceIdentity expected,
        ObservedPhase phase, std::string detail) {
        emit(TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>{
            std::move(presented), RejectedReduction{attempted, std::move(expected), phase}},
            std::nullopt, std::move(detail));
    }

    void emit_illegal(TraceIdentity presented, Reduction attempted, TraceIdentity expected,
        ObservedPhase phase, std::string detail) {
        emit(TraceEvent<Mark::illegal, TraceIdentity, RejectedReduction>{
            std::move(presented), RejectedReduction{attempted, std::move(expected), phase}},
            std::nullopt, std::move(detail));
    }

    TraceIdentity expected_identity() const {
        if (outstanding_) return TraceEffect{outstanding_->ticket, outstanding_->op};
        if (program_) return program_->lease;
        return std::monostate{};
    }

    // ---- bounded queues ----
    void push_user(UserInput const& input) {
        std::lock_guard<std::mutex> lock{mu_};
        users_.push_back(input);
    }

    std::size_t user_count() const {
        std::lock_guard<std::mutex> lock{mu_};
        return users_.size() + queued_user_inputs_;
    }

    // Only normalized users can open a turn or be folded into a prefix; one still
    // sitting in the arrival queue is admitted after its own reduction.
    std::size_t ready_user_count() const {
        std::lock_guard<std::mutex> lock{mu_};
        return users_.size();
    }

    UserInput pop_user() {
        std::lock_guard<std::mutex> lock{mu_};
        UserInput input = std::move(users_.front());
        users_.pop_front();
        return input;
    }

    std::vector<UserInput> user_prefix(std::size_t limit) {
        std::lock_guard<std::mutex> lock{mu_};
        std::size_t const count = std::min(limit, users_.size());
        return std::vector<UserInput>(users_.begin(), users_.begin() + static_cast<std::ptrdiff_t>(count));
    }

    void drop_users(std::size_t count) {
        std::lock_guard<std::mutex> lock{mu_};
        count = std::min(count, users_.size());
        users_.erase(users_.begin(), users_.begin() + static_cast<std::ptrdiff_t>(count));
    }

    View current_view() {
        View view;
        view.phase = phase_;
        view.barriers = barriers_;
        view.pending_users = user_count();
        view.other_work = pending_close_.has_value() || fence_.has_value();
        return view;
    }

    bool other_work() const { return pending_close_.has_value() || fence_.has_value(); }

    void publish_view() {
        View view = current_view();
        std::lock_guard<std::mutex> lock{mu_};
        view_cache_ = std::move(view);
    }

    // ---- reductions ----
    bool apply(Reduction event, Lease const& lease) {
        auto const target = transition(observed_phase(phase_), event);
        if (!target) return false;
        switch (*target) {
        case ObservedPhase::idle: phase_ = Idle{}; break;
        case ObservedPhase::running: phase_ = Running{lease}; break;
        case ObservedPhase::finalizing: phase_ = Finalizing{lease}; break;
        }
        return true;
    }

    void admit() {
        if (generation_ == std::numeric_limits<std::uint64_t>::max()) {
            // Generations are positive and never reused: exhaustion fails closed.
            emit_failure(std::monostate{}, FaultKind::unavailable, Extent::not_applied,
                std::nullopt, "generation_exhausted");
            return;
        }
        UserInput opening = pop_user();
        ++generation_;
        Lease const lease{opening.message_id, TurnKind::chat, generation_};
        if (!apply(Reduction::admit, lease)) return;
        program_ = Program{};
        program_->lease = lease;
        program_->opening = std::move(opening);
        program_->round = 1;
        program_->stage = Stage::open;
        emit_reserved(lease);
    }

    void latch_stop() {
        if (!program_ || program_->stop_latched) return;
        program_->stop_latched = true;
        program_->stop_pending = false;
        program_->exit = ExitKind::interrupted;
        program_->exit_reason = "interrupted";
        // Cancellation of an accepted contribution keeps its authority and moves the
        // phase to finalizing; only the matching receipt releases it.
        (void)apply(Reduction::cancel, program_->lease);
        emit(TraceEvent<Mark::stop_latched, Lease>{program_->lease, std::monostate{}}, std::nullopt,
            "stop_after_batch");
    }

    // Ends the program: the phase moves to finalizing and the close effect follows.
    void finish_program(ExitKind kind, std::string reason) {
        if (!program_ || program_->closing) return;
        program_->exit = kind;
        program_->exit_reason = std::move(reason);
        program_->closing = true;
        program_->stop_pending = false;
        program_->stage = Stage::close;
        emit(TraceEvent<Mark::program_finished, Lease, ExitKind>{program_->lease, kind}, std::nullopt,
            program_->exit_reason);
        (void)apply(Reduction::program_finished, program_->lease);
    }

    // The only release boundary: the matching joined task receipt.
    void release(Lease const& lease) {
        if (!apply(Reduction::task_finished, lease)) return;
        emit(TraceEvent<Mark::released, Lease>{lease, std::monostate{}}, std::nullopt);
        program_.reset();
    }

    void retain_close(PendingClose pending, std::optional<FaultKind> diagnostic) {
        CloseCode const code{MemoryStatus::pending, pending.point, diagnostic};
        TraceEffect const close_effect{pending.original, TraceOp::close_turn};
        emit(TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>{close_effect, code},
            std::nullopt, pending.reason);
        pending_close_ = std::move(pending);
    }

    void reduce_event(Event& event) {
        std::visit([this](auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, UserInput>) {
                push_user(value);
                emit_queued(value.message_id);
            } else if constexpr (std::is_same_v<T, Interrupt>) {
                interrupt(value.owner);
            } else if constexpr (std::is_same_v<T, Barrier>) {
                // Barriers are orthogonal to phase and hold nothing else.
                if (value.enabled) barriers_.insert(value.name);
                else barriers_.erase(value.name);
            } else {
                task_receipt(value.owner);
            }
        }, event);
    }

    void interrupt(Lease const& presented) {
        ObservedPhase const phase = observed_phase(phase_);
        if (!program_ || phase == ObservedPhase::idle) {
            emit_stale(presented, Reduction::cancel, std::monostate{}, phase, "no_live_lease");
            return;
        }
        if (!same_lease(presented, program_->lease)) {
            emit_stale(presented, Reduction::cancel, program_->lease, phase, "stale_owner");
            return;
        }
        if (program_->closing || program_->stop_latched) return; // repeated matching stop
        cooperative_stop();
    }

    // A normal stop: an accepted contribution keeps its authority and settles; an
    // unaccepted generation is cancelled and abandoned without a successor request.
    void cooperative_stop() {
        if (!program_) return;
        if (program_->published) {
            latch_stop();
            return;
        }
        program_->exit = ExitKind::interrupted;
        program_->exit_reason = "interrupted";
        if (outstanding_) {
            program_->stop_pending = true;
            if (outstanding_->op == TraceOp::accept) return; // decide on the publication receipt
            if (!outstanding_->cancel_requested) {
                outstanding_->cancel_requested = true;
                port_.cancel_generation(outstanding_->ticket);
            }
            return;
        }
        finish_program(ExitKind::interrupted, "interrupted");
    }

    void task_receipt(Lease const& presented) {
        ObservedPhase const phase = observed_phase(phase_);
        if (!program_ || phase == ObservedPhase::idle) {
            emit_stale(presented, Reduction::task_finished, std::monostate{}, phase, "no_live_lease");
            return;
        }
        if (!same_lease(presented, program_->lease)) {
            emit_stale(presented, Reduction::task_finished, program_->lease, phase, "stale_owner");
            return;
        }
        // The loop emits its own matching receipt once both close stages are
        // consumed; an external one cannot shorten that obligation.
        emit_illegal(presented, Reduction::task_finished, program_->lease, phase,
            "close_not_settled");
    }

    void reduce_completion(Completion done) {
        bool const awaited = outstanding_ && same_ticket(outstanding_->ticket, done.ticket)
            && outstanding_->op == done.op;
        if (!awaited) {
            emit_stale(TraceEffect{done.ticket, done.op}, Reduction::effect_completion,
                expected_identity(), observed_phase(phase_), "stale_receipt");
            return;
        }
        bool const cancelled = outstanding_->cancel_requested;
        outstanding_.reset();

        CompletionCode code;
        if (done.fault) {
            code = FailureCode{done.fault->kind, done.fault->extent};
        } else if (done.op == TraceOp::close_turn) {
            CloseReceipt const& receipt = std::get<CloseReceipt>(done.value);
            code = CloseCode{memory_status(receipt.memory), receipt.checkpoint,
                receipt.diagnostic ? std::optional<FaultKind>{receipt.diagnostic->kind} : std::nullopt};
        }
        emit_completed(done.ticket, done.op, std::move(code));

        if (done.op == TraceOp::close_turn) {
            handle_close(done.ticket, std::get<CloseReceipt>(done.value));
            return;
        }
        if (done.fault) {
            handle_fault(done.op, *done.fault, cancelled);
        } else {
            handle_success(done);
        }
        // An interrupt that raced the terminal is decided by that terminal.
        if (program_ && program_->stop_pending && !program_->closing) {
            finish_program(ExitKind::interrupted, "interrupted");
        }
    }

    void handle_success(Completion const& done) {
        Ticket const& ticket = done.ticket;
        TraceOp const op = done.op;
        switch (op) {
        case TraceOp::open: {
            emit_point(ticket, op, std::get<Point>(done.value).persistence);
            program_->stage = Stage::preflight;
            break;
        }
        case TraceOp::preflight: {
            if (std::holds_alternative<NeedsCompaction>(std::get<PreflightResult>(done.value))) {
                // No substitute compaction policy exists in this slice.
                emit_failure(TraceEffect{ticket, op}, FaultKind::unsupported, Extent::not_applied,
                    round_for(op), "unsupported_compaction");
                finish_program(ExitKind::aborted, "unsupported_compaction");
                break;
            }
            bool const chat = program_->lease.kind == TurnKind::chat;
            if (chat && program_->round >= 2 && !program_->injected && ready_user_count() > 0) {
                program_->stage = Stage::interject;
            } else {
                program_->stage = Stage::generate;
            }
            break;
        }
        case TraceOp::interject: {
            Merged const merged = std::get<Merged>(done.value);
            emit(TraceEvent<Mark::safe_point, TraceEffect, Merged>{TraceEffect{ticket, op}, merged},
                round_for(op));
            drop_users(merged.acknowledged_prefix);
            program_->injected = true;
            program_->stage = Stage::preflight; // recompute once after the append
            break;
        }
        case TraceOp::generate: {
            program_->draft = std::get<DraftRef>(done.value);
            program_->stage = Stage::accept;
            break;
        }
        case TraceOp::accept: {
            emit(TraceEvent<Mark::batch_accepted, TraceEffect>{TraceEffect{ticket, op}, std::monostate{}},
                round_for(op));
            program_->published = true;
            if (program_->stop_pending) latch_stop();
            if (auto const* batch = std::get_if<Batch>(&std::get<AcceptResult>(done.value))) {
                program_->batch = *batch;
                program_->next_call = 0;
                if (std::holds_alternative<MidTextRef>(batch->mid_text)) {
                    // A confirmed batch presents its continuing text once, before the
                    // first call; an accepted batch is not discarded by a stop.
                    program_->mid_text = std::get<MidTextRef>(batch->mid_text);
                    program_->stage = Stage::present_update;
                } else {
                    program_->stage = batch->ordered_calls.empty() ? Stage::seal : Stage::invoke;
                }
            } else {
                program_->final_text = std::get<Answer>(std::get<AcceptResult>(done.value)).final_text;
                program_->sealing_answer = true;
                program_->stage = Stage::seal;
            }
            break;
        }
        case TraceOp::invoke: {
            RecordedResult const recorded = std::get<RecordedResult>(done.value);
            emit(TraceEvent<Mark::result_recorded, TraceEffect, RecordedResult>{
                TraceEffect{ticket, op}, recorded}, round_for(op));
            ++program_->next_call;
            program_->stage = program_->next_call < program_->batch.ordered_calls.size()
                ? Stage::invoke : Stage::seal;
            break;
        }
        case TraceOp::seal_round: {
            emit_point(ticket, op, std::get<Point>(done.value).persistence);
            if (program_->stop_latched) {
                finish_program(ExitKind::interrupted, "interrupted");
            } else if (program_->sealing_answer) {
                program_->stage = Stage::reply;
            } else {
                ++program_->round;
                program_->injected = false;
                program_->sealing_answer = false;
                program_->stage = Stage::preflight;
            }
            break;
        }
        case TraceOp::present_update: {
            // Local presentation only: not an outbox acceptance and no reply ID.
            program_->stage = program_->batch.ordered_calls.empty() ? Stage::seal : Stage::invoke;
            break;
        }
        case TraceOp::reply: {
            OutboxAccepted const accepted = std::get<OutboxAccepted>(done.value);
            emit(TraceEvent<Mark::local_reply_accepted, TraceEffect, OutboxAccepted>{
                TraceEffect{ticket, op}, accepted}, round_for(op));
            finish_program(ExitKind::completed, "completed");
            break;
        }
        case TraceOp::close_turn:
            break; // handled before the success dispatch
        }
    }

    void handle_fault(TraceOp op, Fault const& fault, bool cancelled) {
        // A terminal whose extent is unknown stays reportable in Drain.
        if (fault.extent == Extent::uncertain) unresolved_.push_back(fault);
        if (!program_) return;
        ExitKind kind = ExitKind::aborted;
        std::string reason = std::string("fault:") + fault_name(fault.kind) + ":" + op_name(op);
        if (cancelled || fault.kind == FaultKind::cancelled) {
            kind = ExitKind::interrupted;
            reason = "interrupted";
        }
        finish_program(kind, std::move(reason));
    }

    void handle_close(Ticket const& ticket, CloseReceipt const& receipt) {
        if (receipt.checkpoint == ClosePoint::saved) {
            emit(TraceEvent<Mark::point_saved, TraceEffect>{
                TraceEffect{ticket, TraceOp::close_turn}, std::monostate{}}, std::nullopt);
        } else if (receipt.checkpoint == ClosePoint::degraded) {
            emit(TraceEvent<Mark::point_degraded, TraceEffect>{
                TraceEffect{ticket, TraceOp::close_turn}, std::monostate{}}, std::nullopt);
        }
        std::optional<FaultKind> const diagnostic =
            receipt.diagnostic ? std::optional<FaultKind>{receipt.diagnostic->kind} : std::nullopt;
        ExitKind const kind = pending_close_ ? pending_close_->kind
            : (program_ ? program_->exit : ExitKind::aborted);
        std::string const reason = pending_close_ ? pending_close_->reason
            : (program_ ? program_->exit_reason : std::string{"close_rejected"});

        if (std::holds_alternative<MemoryClosed>(receipt.memory)) {
            pending_close_.reset();
        } else if (std::holds_alternative<ClosePending>(receipt.memory)) {
            retain_close(PendingClose{ticket, kind, reason, receipt.checkpoint}, diagnostic);
        } else {
            // Unconfirmed is terminal for this session: the fence is never lifted.
            pending_close_.reset();
            fence_ = UnconfirmedCloseResidue{ticket, std::get<CloseUnconfirmed>(receipt.memory),
                receipt.checkpoint};
            emit(TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>{
                TraceEffect{ticket, TraceOp::close_turn},
                CloseCode{MemoryStatus::unconfirmed, receipt.checkpoint, diagnostic}},
                std::nullopt, std::get<CloseUnconfirmed>(receipt.memory).reason);
        }
        if (program_ && program_->closing) release(program_->lease);
    }

    // ---- effect submission ----
    Ticket next_ticket() { return Ticket{program_->lease, next_sequence_++}; }

    template<class Op>
    Enqueue dispatch(Ticket const& ticket, Op input, TraceOp op) {
        Request<Op> request{ticket, std::move(input),
            [this, ticket, op](Terminal<Op> terminal) { deliver<Op>(ticket, op, std::move(terminal)); }};
        Enqueue const result = port_.submit(Effect{std::move(request)});
        if (result == Enqueue::queued) {
            outstanding_ = Outstanding{ticket, op, false};
            emit_submitted(ticket, op);
        } else {
            outstanding_.reset();
            emit_rejected(ticket, op, result);
        }
        return result;
    }

    template<class Op>
    bool launch(Op input, TraceOp op) {
        Ticket const ticket = next_ticket();
        Enqueue const result = dispatch(ticket, std::move(input), op);
        if (result == Enqueue::queued) return true;
        // Rejected before execution: the boundary is known not applied, so it is
        // terminal evidence rather than an unresolved operation.
        Fault const fault{rejected_kind(result), Extent::not_applied,
            std::string(op_name(op)) + " rejected at submit"};
        emit_failure(TraceEffect{ticket, op}, fault.kind, fault.extent, round_for(op), fault.diagnostic);
        if (op == TraceOp::close_turn) {
            ExitKind const kind = program_ ? program_->exit : ExitKind::aborted;
            std::string const reason = program_ ? program_->exit_reason : std::string{"close_rejected"};
            retain_close(PendingClose{ticket, kind, reason, ClosePoint::not_attempted}, fault.kind);
            release(program_->lease);
            return false;
        }
        if (op == TraceOp::open) {
            // The task cannot start: matching rollback of this reservation only, with
            // no L1 turn open and therefore no close effect.
            finish_program(ExitKind::aborted, "startup_rollback");
            release(program_->lease);
            return false;
        }
        finish_program(ExitKind::aborted, "effect_rejected");
        return true;
    }

    // One submitted effect per step; every stage names exactly one operation.
    bool step() {
        if (!program_ || outstanding_) return false;
        switch (program_->stage) {
        case Stage::open:
            return launch(Open{program_->opening}, TraceOp::open);
        case Stage::preflight:
            return launch(Preflight{}, TraceOp::preflight);
        case Stage::interject:
            return launch(Interject{user_prefix(limits_.queued_users)}, TraceOp::interject);
        case Stage::generate:
            return launch(Generate{}, TraceOp::generate);
        case Stage::accept:
            return launch(Accept{program_->draft}, TraceOp::accept);
        case Stage::invoke:
            return launch(Invoke{program_->batch.handle,
                program_->batch.ordered_calls[program_->next_call]}, TraceOp::invoke);
        case Stage::seal: {
            std::variant<BatchRef, AnswerRound> const round = program_->sealing_answer
                ? std::variant<BatchRef, AnswerRound>{AnswerRound{}}
                : std::variant<BatchRef, AnswerRound>{program_->batch.handle};
            return launch(SealRound{round}, TraceOp::seal_round);
        }
        case Stage::present_update:
            return launch(PresentUpdate{program_->mid_text}, TraceOp::present_update);
        case Stage::reply:
            return launch(Reply{program_->final_text}, TraceOp::reply);
        case Stage::close:
            return launch(CloseTurn{program_->exit, program_->exit_reason}, TraceOp::close_turn);
        }
        return false;
    }

    void pump() {
        // Bounded: each pass either admits one turn or issues one effect.
        for (int pass = 0; pass < 8; ++pass) {
            if (program_) {
                if (!step()) return;
                continue;
            }
            if (closing_ || ready_user_count() == 0) return;
            Admission const reason = admission(current_view(), TurnKind::chat);
            if (reason != Admission::eligible) {
                emit_refused(reason);
                return;
            }
            admit();
        }
    }

    // Shutdown: quiesce ingress, make progress on completions and retained cleanup
    // without admitting a successor.
    void drive_shutdown() {
        if (program_) {
            if (!program_->closing) cooperative_stop();
            return;
        }
        if (outstanding_) return;
        if (pending_close_ && !close_retry_done_) {
            // Retry only a known pending close: memory cleanup, same original ticket.
            close_retry_done_ = true;
            PendingClose const retained = *pending_close_;
            (void)dispatch(retained.original, CloseTurn{retained.kind, retained.reason},
                TraceOp::close_turn);
        }
    }

    bool ready_to_join() const {
        if (program_ || outstanding_) return false;
        if (pending_close_ && !close_retry_done_) return false;
        return true;
    }

    Drain drain() const {
        Drain result;
        result.unresolved = unresolved_;
        if (pending_close_) {
            result.unresolved.push_back(Fault{FaultKind::closure_pending, Extent::not_applied,
                "known pending close retained: " + pending_close_->reason});
        }
        if (fence_) result.terminal_close = fence_;
        result.clean = result.unresolved.empty() && !fence_;
        return result;
    }

    template<class Op>
    void deliver(Ticket const& ticket, TraceOp op, Terminal<Op> terminal) {
        Completion done{ticket, op, std::nullopt, std::monostate{}};
        if constexpr (std::is_same_v<Op, CloseTurn>) {
            done.value = std::move(terminal);
        } else if (auto* fault = std::get_if<Fault>(&terminal)) {
            done.fault = std::move(*fault);
        } else {
            done.value = std::move(std::get<typename Op::Result>(terminal));
        }
        std::lock_guard<std::mutex> lock{mu_};
        if (retired_) return;
        work_.push_back(std::move(done));
        cv_.notify_one();
    }

    void run() {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock{mu_};
                cv_.wait(lock, [this] { return shutdown_tick_ || !work_.empty(); });
                shutdown_tick_ = false;
            }
            std::optional<std::variant<Event, Completion>> item;
            {
                std::lock_guard<std::mutex> lock{mu_};
                if (!work_.empty()) {
                    item = std::move(work_.front());
                    work_.pop_front();
                    if (auto const* event = std::get_if<Event>(&*item)) {
                        if (queued_events_ > 0) --queued_events_;
                        if (std::holds_alternative<UserInput>(*event) && queued_user_inputs_ > 0) {
                            --queued_user_inputs_;
                        }
                    }
                }
            }
            if (item) {
                if (auto* completion = std::get_if<Completion>(&*item)) {
                    reduce_completion(std::move(*completion));
                } else if (auto* event = std::get_if<Event>(&*item)) {
                    // Ingress is quiesced at stop; a receipt still has to settle.
                    if (!closing_) reduce_event(*event);
                }
            }
            // Shutdown drives the owned program to its close; it never admits.
            if (closing_) drive_shutdown();
            pump();
            publish_view();
            if (closing_ && ready_to_join()) return;
        }
    }
};

Resident::Resident(Limits limits, EffectPort& port, Observer& observer)
    : state_(std::make_unique<State>(limits, port, observer)) {
    state_->start();
}

Resident::~Resident() { (void)state_->join(); }

Enqueue Resident::post(Event event) { return state_->post(std::move(event)); }

View Resident::snapshot() const { return state_->view(); }

Drain Resident::stop_and_join() { return state_->join(); }

} // namespace pal::native_v1
