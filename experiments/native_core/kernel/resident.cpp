// Native resident kernel: one owner loop, bounded queues, phase reducer and the
// turn program for a joined resident session.
//
// The single-owner reduction runs on the Flux Foundry bounded libuv executor: every
// event, completion and shutdown tick is a task on one caller-owned uv loop, so the
// loop thread stays the only writer of turn state. Admission is bounded twice: by the
// kernel's own quota counters and by the executor's fixed-capacity ring, which is sized
// with headroom so a receipt can never be starved behind a full user queue. No mutex and
// no condition variable is involved; producers never block. The public header
// (pal_native/resident.hpp) names no executor type, so the seam stays private.
//
// The phase relation is rendered from the Jacquard spec through the generated DSL; keep
// it out of this file rather than hand-copying scheduling.py.

#include "pal_native/resident.hpp"

#include "resident_phase.hpp"

#include <uv.h>

#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#elif __has_include(<executor/uv_executor.h>)
#include <executor/uv_executor.h>
#else
#error "Flux Foundry headers are required: set PAL_NATIVE_FF_INCLUDE_DIR to the pinned build tree"
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace pal::native_v1 {

namespace {

// How many queued tasks one executor callback drains before yielding to libuv.
constexpr std::size_t kDrainBudget = 32;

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

// The phase relation is not written here: resident_phase.inc declares it in the Jacquard
// DSL, and this translation unit only maps the kernel's vocabulary onto the generated
// states and events. An undeclared pair has no successor by construction.
constexpr phase_relation::State generated_state(ObservedPhase phase) noexcept {
    switch (phase) {
    case ObservedPhase::idle: return phase_relation::State::Idle;
    case ObservedPhase::running: return phase_relation::State::Running;
    case ObservedPhase::finalizing: return phase_relation::State::Finalizing;
    }
    return phase_relation::State::COUNT;
}

constexpr phase_relation::Event generated_event(Reduction event) noexcept {
    switch (event) {
    case Reduction::admit: return phase_relation::Event::Admit;
    case Reduction::program_finished: return phase_relation::Event::ProgramFinished;
    case Reduction::cancel: return phase_relation::Event::Cancel;
    case Reduction::task_finished: return phase_relation::Event::TaskFinished;
    case Reduction::effect_completion: return phase_relation::Event::EffectCompletion;
    }
    return phase_relation::Event::COUNT;
}

constexpr std::optional<ObservedPhase> observed_phase_of(phase_relation::State state) noexcept {
    switch (state) {
    case phase_relation::State::Idle: return ObservedPhase::idle;
    case phase_relation::State::Running: return ObservedPhase::running;
    case phase_relation::State::Finalizing: return ObservedPhase::finalizing;
    case phase_relation::State::COUNT: break;
    }
    return std::nullopt;
}

std::optional<ObservedPhase> transition(ObservedPhase from, Reduction event) {
    return observed_phase_of(phase_relation::successor(generated_state(from), generated_event(event)));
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
        if (closing_.load(std::memory_order_acquire)) return Enqueue::closed;
        bool const is_user = std::holds_alternative<UserInput>(event);
        if (is_user) {
            std::size_t queued = queued_users_.load(std::memory_order_acquire);
            for (;;) {
                if (staged_users_.load(std::memory_order_acquire) + queued >= limits_.queued_users) {
                    return Enqueue::full;
                }
                if (queued_users_.compare_exchange_weak(queued, queued + 1,
                        std::memory_order_acq_rel, std::memory_order_acquire)) {
                    break;
                }
            }
        }
        std::size_t in_flight = events_in_flight_.load(std::memory_order_acquire);
        for (;;) {
            if (in_flight >= limits_.queued_events) {
                release_user_quota(is_user);
                return Enqueue::full;
            }
            if (events_in_flight_.compare_exchange_weak(in_flight, in_flight + 1,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                break;
            }
        }
        // Wait for the loop's executor to exist; it is constructed once, immediately.
        while (!executor_ready_.load(std::memory_order_acquire)
            && !loop_done_.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        auto held = std::make_unique<Event>(std::move(event));
        flux_foundry::task_wrapper_sbo task{[this, held = std::move(held)]() noexcept {
            ingest(std::move(*held));
        }};
        bool const accepted = !loop_done_.load(std::memory_order_acquire)
            && executor_ && executor_->try_dispatch(std::move(task));
        if (!accepted) {
            (void)events_in_flight_.fetch_sub(1, std::memory_order_acq_rel);
            release_user_quota(is_user);
            return closing_.load(std::memory_order_acquire) ? Enqueue::closed : Enqueue::full;
        }
        return Enqueue::queued;
    }

    View view() const {
        auto const held = view_.load(std::memory_order_acquire);
        return held ? *held : View{};
    }

    // Idempotent quiescence: stop ingress, finish or abort the owned turn, join the
    // loop and report what stayed unresolved.
    Drain join() {
        closing_.store(true, std::memory_order_release);
        if (worker_.get_id() == std::this_thread::get_id()) return drain();
        if (worker_.joinable()) {
            while (!executor_ready_.load(std::memory_order_acquire)
                && !loop_done_.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            // One tick so an idle loop observes the close and can finish; the close
            // itself stays on the loop thread and is idempotent.
            while (!loop_done_.load(std::memory_order_acquire)) {
                flux_foundry::task_wrapper_sbo tick{[this]() noexcept { after_item(); }};
                if (executor_ && executor_->try_dispatch(std::move(tick))) break;
                std::this_thread::yield();
            }
            worker_.join();
        }
        retired_.store(true, std::memory_order_release); // no later callback may mutate a joined session
        if (final_drain_) return *final_drain_;
        return drain();
    }

    void release_user_quota(bool is_user) {
        if (is_user) (void)queued_users_.fetch_sub(1, std::memory_order_acq_rel);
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

    // ---- ingress shared with producers: atomics only, never a lock ----
    mutable std::atomic<bool> closing_{false};
    std::atomic<bool> retired_{false};
    std::atomic<bool> executor_ready_{false};
    std::atomic<bool> loop_done_{false};
    // Posted events not yet reduced; their own quota, so the executor ring never has to
    // reject an event for a reason the caller cannot see.
    std::atomic<std::size_t> events_in_flight_{0};
    std::atomic<std::size_t> queued_users_{0};
    std::atomic<std::size_t> staged_users_{0};
    std::atomic<std::shared_ptr<View const>> view_{};

    Limits const limits_;
    EffectPort& port_;
    Observer& observer_;
    std::thread worker_;

    // Owner-loop input; staged_users_ mirrors its size for producers.
    std::deque<UserInput> users_;

    // One caller-owned libuv loop; uv_run and the executor live on worker_ only. The
    // executor is engaged on that thread and never reset: after the loop closed its
    // handle a destructor close() is already a no-op, while resetting it earlier would
    // race a producer's dispatch.
    uv_loop_t loop_{};
    std::optional<flux_foundry::uv_executor> executor_;
    std::optional<Drain> final_drain_;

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

    // ---- bounded queues (owner loop only; staged_users_ mirrors the size) ----
    void push_user(UserInput const& input) {
        users_.push_back(input);
        staged_users_.store(users_.size(), std::memory_order_release);
    }

    std::size_t user_count() const {
        return staged_users_.load(std::memory_order_acquire)
            + queued_users_.load(std::memory_order_acquire);
    }

    // Only normalized users can open a turn or be folded into a prefix; one still
    // sitting in the arrival queue is admitted after its own reduction.
    std::size_t ready_user_count() const {
        return staged_users_.load(std::memory_order_acquire);
    }

    UserInput pop_user() {
        UserInput input = std::move(users_.front());
        users_.pop_front();
        staged_users_.store(users_.size(), std::memory_order_release);
        return input;
    }

    std::vector<UserInput> user_prefix(std::size_t limit) {
        std::size_t const count = std::min(limit, users_.size());
        return std::vector<UserInput>(users_.begin(), users_.begin() + static_cast<std::ptrdiff_t>(count));
    }

    void drop_users(std::size_t count) {
        count = std::min(count, users_.size());
        users_.erase(users_.begin(), users_.begin() + static_cast<std::ptrdiff_t>(count));
        staged_users_.store(users_.size(), std::memory_order_release);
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
        view_.store(std::make_shared<View const>(current_view()), std::memory_order_release);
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
        if (retired_.load(std::memory_order_acquire) || loop_done_.load(std::memory_order_acquire)
            || !executor_) {
            // The joined or joining session reports residue in its drain; it never
            // mutates turn state from a late receipt.
            return;
        }
        auto held = std::make_unique<Completion>(std::move(done));
        flux_foundry::task_wrapper_sbo task{[this, held = std::move(held)]() noexcept {
            ingest_completion(std::move(*held));
        }};
        // Receipts have their own ring headroom, so rejection here would be a caller
        // contract violation; FF terminates instead of dropping a receipt.
        executor_->dispatch(std::move(task));
    }

    // ---- owner-loop entry points ----
    void ingest(Event event) {
        bool const is_user = std::holds_alternative<UserInput>(event);
        if (is_user) (void)queued_users_.fetch_sub(1, std::memory_order_acq_rel);
        (void)events_in_flight_.fetch_sub(1, std::memory_order_acq_rel);
        // Ingress is quiesced at stop; a receipt still has to settle.
        if (!closing_.load(std::memory_order_acquire)) reduce_event(event);
        after_item();
    }

    void ingest_completion(Completion done) {
        reduce_completion(std::move(done));
        after_item();
    }

    void after_item() {
        // Shutdown drives the owned program to its close; it never admits.
        if (closing_.load(std::memory_order_acquire)) drive_shutdown();
        pump();
        publish_view();
        if (closing_.load(std::memory_order_acquire) && ready_to_join()) {
            // Idempotent: the close gate rejects a second request. Closing on the loop
            // thread releases the async handle once the accepted tasks drained.
            if (executor_) executor_->close();
        }
    }

    void run() {
        if (uv_loop_init(&loop_) != 0) {
            loop_done_.store(true, std::memory_order_release);
            return;
        }
        // Receipts must never wait behind a full event queue: the ring carries the event
        // quota plus one slot per outstanding effect plus one drain budget.
        std::size_t const capacity = limits_.queued_events + limits_.outstanding_effects + kDrainBudget;
        executor_.emplace(std::nothrow, &loop_, capacity, kDrainBudget);
        if (!executor_ || executor_->error() != 0) {
            executor_.reset();
            (void)uv_loop_close(&loop_);
            loop_done_.store(true, std::memory_order_release);
            return;
        }
        publish_view();
        executor_ready_.store(true, std::memory_order_release);
        uv_run(&loop_, UV_RUN_DEFAULT);
        final_drain_ = drain();
        (void)uv_loop_close(&loop_);
        loop_done_.store(true, std::memory_order_release);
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
