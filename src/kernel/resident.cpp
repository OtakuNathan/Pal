// Native resident kernel: one owner loop, bounded queues, phase reducer and the
// turn program for a joined resident session.
//
// The single-owner reduction runs on the Flux Foundry bounded libuv executor: every
// event, completion and shutdown tick is a task on one caller-owned uv loop, so the
// loop thread stays the only writer of turn state. Admission is bounded twice: by the
// kernel's own quota counters and by the executor's fixed-capacity ring, which is sized
// with headroom so a receipt can never be starved behind a full user queue. Turn
// user and deadline identities are admitted on the FF owner. External
// producers transfer owning admission commands, not registry aliases. The public header
// (pal_native/resident.hpp) names no executor type, so the seam stays private.
//
// The phase relation is rendered from the Jacquard spec through the generated DSL; keep
// it out of this file rather than hand-copying scheduling.py.

#include "../include/pal_native/transfer.hpp"
#include "pal_native/resident.hpp"
#if defined(PAL_NATIVE_REQUIRE_RESIDENT_NOEXCEPT) && defined(__cpp_exceptions)
#error "resident kernel must compile with exceptions disabled"
#endif

#include "resident_phase.hpp"
#include "foreground.hpp"
#include "../detail/published_slots.hpp"
#include "../detail/blocking_replies.hpp"
#define SM_DEF "turn_program_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "tool_loop_mode.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "timer_transfer_phase.inc"
#include "jacquard/machine.hpp"

#include <uv.h>

#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#elif __has_include(<executor/uv_executor.h>)
#include <executor/uv_executor.h>
#else
#error "Flux Foundry headers are required: set PAL_NATIVE_FF_INCLUDE_DIR to the pinned build tree"
#endif

#include <algorithm>
#include "pal_native/interop/uv/handle.hpp"
#include "pal_native/interop/uv/thread/start.hpp"
#include "pal_native/variant_access.hpp"
#include <cstdint>
#include <deque>
#include <limits>
#include <latch>
#include <map>
#include <memory>
#include <optional>
#include <new>

#if defined(__cpp_exceptions)
#include <stdexcept>
#endif
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace pal::native_v1 {

namespace {

// How many queued tasks one executor callback drains before yielding to libuv.
constexpr std::size_t kDrainBudget = 32;
constexpr std::uint64_t kNanosecondsPerMillisecond = 1000000;

using PreflightResult = Preflight::Result;
using AcceptResult = std::variant<Batch, Answer>;

ObservedPhase observed_phase(Phase const* phase) {
    static_assert(std::variant_size_v<Phase> == 3);
    if (std::holds_alternative<Idle>(*phase))
        return ObservedPhase::idle;
    if (std::holds_alternative<Running>(*phase))
        return ObservedPhase::running;
    return ObservedPhase::finalizing;
}

// The phase relation is not written here: resident_phase.inc declares it in the Jacquard
// DSL, and this translation unit only maps the kernel's vocabulary onto the generated
// states and events. An undeclared pair has no successor by construction.
constexpr phase_relation::State generated_state(ObservedPhase phase) noexcept {
    switch (phase) {
    case ObservedPhase::idle:
        return phase_relation::State::Idle;
    case ObservedPhase::running:
        return phase_relation::State::Running;
    case ObservedPhase::finalizing:
        return phase_relation::State::Finalizing;
    }
    return phase_relation::State::COUNT;
}

constexpr phase_relation::Event generated_event(Reduction event) noexcept {
    switch (event) {
    case Reduction::admit:
        return phase_relation::Event::Admit;
    case Reduction::program_finished:
        return phase_relation::Event::ProgramFinished;
    case Reduction::cancel:
        return phase_relation::Event::Cancel;
    case Reduction::task_finished:
        return phase_relation::Event::TaskFinished;
    case Reduction::effect_completion:
        return phase_relation::Event::EffectCompletion;
    }
    return phase_relation::Event::COUNT;
}

constexpr std::optional<ObservedPhase> observed_phase_of(phase_relation::State state) noexcept {
    switch (state) {
    case phase_relation::State::Idle:
        return ObservedPhase::idle;
    case phase_relation::State::Running:
        return ObservedPhase::running;
    case phase_relation::State::Finalizing:
        return ObservedPhase::finalizing;
    case phase_relation::State::COUNT:
        break;
    }
    return std::nullopt;
}

std::optional<ObservedPhase> transition(ObservedPhase from, Reduction event) {
    return observed_phase_of(
        phase_relation::successor(generated_state(from), generated_event(event)));
}

bool same_lease(Lease const* left, Lease const* right) {
    return left->generation == right->generation && left->kind == right->kind &&
           left->turn_id == right->turn_id;
}

bool same_ticket(Ticket const* left, Ticket const* right) {
    return left->sequence == right->sequence && same_lease(&left->owner, &right->owner);
}

char const* admission_name(Admission reason) {
    switch (reason) {
    case Admission::eligible:
        return "eligible";
    case Admission::barrier:
        return "barrier";
    case Admission::running:
        return "running";
    case Admission::finalizing:
        return "finalizing";
    case Admission::draining:
        return "draining";
    case Admission::user_priority:
        return "user_priority";
    }
    return "unknown";
}

char const* op_name(TraceOp op) {
    switch (op) {
    case TraceOp::open:
        return "open";
    case TraceOp::preflight:
        return "preflight";
    case TraceOp::interject:
        return "interject";
    case TraceOp::generate:
        return "generate";
    case TraceOp::accept:
        return "accept";
    case TraceOp::invoke:
        return "invoke";
    case TraceOp::seal_round:
        return "seal_round";
    case TraceOp::reply:
        return "reply";
    case TraceOp::close_turn:
        return "close_turn";
    case TraceOp::present_update:
        return "present_update";
    case TraceOp::compact:
        return "compact";
    }
    return "unknown";
}

char const* fault_name(FaultKind kind) {
    switch (kind) {
    case FaultKind::schema:
        return "schema";
    case FaultKind::stale:
        return "stale";
    case FaultKind::unavailable:
        return "unavailable";
    case FaultKind::revoked:
        return "revoked";
    case FaultKind::cancelled:
        return "cancelled";
    case FaultKind::outbox_rejected:
        return "outbox_rejected";
    case FaultKind::closure_pending:
        return "closure_pending";
    case FaultKind::transport:
        return "transport";
    case FaultKind::unsupported:
        return "unsupported";
    }
    return "unknown";
}

// An enqueue rejection means the call never crossed the boundary: known not applied.
FaultKind rejected_kind(Enqueue result) {
    switch (result) {
    case Enqueue::full:
        return FaultKind::unavailable;
    case Enqueue::closed:
        return FaultKind::cancelled;
    case Enqueue::duplicate:
    case Enqueue::invalid:
        return FaultKind::schema;
    case Enqueue::queued:
        break;
    }
    return FaultKind::unavailable;
}

MemoryStatus
memory_status(std::variant<MemoryClosed, ClosePending, CloseUnconfirmed> const* memory) {
    if (std::holds_alternative<MemoryClosed>(*memory))
        return MemoryStatus::closed;
    if (std::holds_alternative<ClosePending>(*memory))
        return MemoryStatus::pending;
    return MemoryStatus::unconfirmed;
}

} // namespace

Admission View::admission(TurnKind kind) const {
    // Same priority as scheduling.admission_reason: barriers, phase, draining
    // work, then queued users ahead of background.
    if (!barriers.empty())
        return Admission::barrier;
    switch (observed_phase(&phase)) {
    case ObservedPhase::running:
        return Admission::running;
    case ObservedPhase::finalizing:
        return Admission::finalizing;
    case ObservedPhase::idle:
        break;
    }
    if (other_work)
        return Admission::draining;
    if (kind != TurnKind::chat && pending_users > 0)
        return Admission::user_priority;
    return Admission::eligible;
}

namespace {
struct PublishedView {
    View view;
    std::optional<Lease> active_owner() const {
        if (auto* running = std::get_if<Running>(&view.phase))
            return running->owner;
        if (auto* finishing = std::get_if<Finalizing>(&view.phase))
            return finishing->owner;
        return {};
    }
    ControlFacts control;
};
ControlFacts control_facts_for(View const* v) {
    auto phase = observed_phase(&v->phase);
    bool main = phase != ObservedPhase::idle, side = v->temporary_hold.has_value();
    ControlFacts result;
    result.active_turns = std::size_t(main) + std::size_t(side);
    result.queued_inputs = v->pending_users;
    for (auto barrier = v->barriers.cbegin(); barrier != v->barriers.cend(); ++barrier) {
        result.quiescing |= barrier->starts_with("quiescing");
        result.memory_maintenance |= *barrier == "memory_maintenance";
    }
    result.compaction_active = v->compaction_active;
    result.background_eligible = v->admission(TurnKind::background) == Admission::eligible;
    result.effects_drained = !main && !v->owner_work_active && !side;
    if (result.quiescing)
        result.activity = ControlActivity::quiescing;
    else if (result.memory_maintenance)
        result.activity = ControlActivity::maintenance;
    else if (phase == ObservedPhase::finalizing)
        result.activity = ControlActivity::finalizing;
    else if (main)
        result.activity = ControlActivity::running;
    else if (side)
        result.activity = ControlActivity::side_turn;
    else if (v->pending_users)
        result.activity = ControlActivity::queued;
    if (main)
        result.busy = ControlBusy::main_turn;
    else if (side)
        result.busy = ControlBusy::side_turn;
    else if (v->pending_users)
        result.busy = ControlBusy::queued;
    else if (!v->barriers.empty() || v->other_work)
        result.busy = ControlBusy::maintenance;
    return result;
}
}
class Resident::State {
    struct Deadline;
    static void run_worker(State* state) noexcept {
        state->enter_loop();
    }
    using QueuedTask = flux_foundry::task_wrapper_sbo;
    // FF owns synchronization. Producers can enqueue only, never dispatch
    // inline (including a synchronous completion during submit).
    class LoopQueue {
        flux_foundry::uv_executor executor_;

      public:
        struct Sender {
            flux_foundry::uv_executor* const queue;
            bool enqueue(QueuedTask task) const noexcept {
                return queue->try_dispatch_batch(&task, 1) == 1;
            }
        };
        Sender const sender{&executor_};

        LoopQueue(uv_loop_t* loop, std::size_t capacity, std::size_t budget) noexcept
            : executor_(std::nothrow, loop, capacity, budget) {}
        int error() const noexcept {
            return executor_.error();
        }
        bool enqueue(QueuedTask task) noexcept {
            return sender.enqueue(transfer::move(task));
        }
        void close() noexcept {
            executor_.close();
        }
    };
    using Inbox = lease::access::shared_access<LoopQueue::Sender const, lease::access::shared>;
    // Late receipts pin only this gate. It borrows the owner's queue until
    // close drains its last producer. No completion retains the resident.

    class ReceiptRoute {
        flux_foundry::detail::close_gate gate_;
        std::optional<Inbox> queue_;

      public:
        void bind(Inbox queue) noexcept {
            queue_.emplace(transfer::move(queue));
        }
        template <class F, class... A> void send(F prepare, A... args) noexcept {
            if (!gate_.try_acquire())
                return;
            struct Participant {
                flux_foundry::detail::close_gate* gate;
                ~Participant() noexcept {
                    gate->release();
                }
            } participant{&gate_};
            // Each outstanding effect owns one reserved receipt slot.
            // Losing a transferred terminal would strand its owner.
            auto task = prepare(transfer::move(args)...);
            if (!(*queue_)->enqueue(transfer::move(task)))
                std::terminate();
        }
        void close() noexcept {
            if (!gate_.request_close())
                return;
            while (!gate_.drained())
                std::this_thread::yield();
            queue_.reset();
        }
    };

  public:
    State(Limits limits, ResidentPorts ports)
        : events_in_flight_(limits.queued_events),
          replies_(std::min<std::size_t>(256, std::max<std::size_t>(8, limits.queued_events))),
          timer_admissions_in_flight_(limits.queued_events),
          timer_cancels_in_flight_(limits.queued_events), owner_reserved_(limits.queued_events),
          limits_(limits), has_work_(bool(ports.work)),
          ports_(std::in_place, transfer::move(ports)), receipt_route_(flux_foundry::in_place) {}
    bool reply_capacity_ready() const noexcept {
        return bool(replies_) && bool(receipt_route_);
    }
    static bool valid_limits(Limits limits) noexcept {
        return limits.queued_users && limits.queued_events && limits.outstanding_effects &&
               limits.outstanding_effects <=
                   std::numeric_limits<std::size_t>::max() - kDrainBudget - 8 &&
               limits.queued_events <= (std::numeric_limits<std::size_t>::max() - kDrainBudget - 8 -
                                        limits.outstanding_effects) /
                                           5;
    }
    ~State() {
        if (active_owner_ == this)
            std::terminate();
        (void)join();
    }

    void enter_loop() {
        active_owner_ = this;
        run();
        active_owner_ = nullptr;
    }
    int start(ForegroundPin foreground) noexcept {
        if (foreground)
            foreground_.emplace(transfer::move(foreground));
        if (foreground_) {
            worker_started_ =
                (*foreground_)->grant(flux_foundry::task_wrapper_sbo{[this]() noexcept {
                    enter_loop();
                }});
            return worker_started_ ? 0 : EBUSY;
        }
        uv_thread_t thread{};
        auto code = interop::start_thread<State, run_worker>(&thread, this);
        worker_started_ = code == 0;
        if (worker_started_)
            worker_.emplace(thread);
        // Retain the constructor's positive POSIX system error convention.
        return code < 0 ? -code : code;
    }
    std::optional<ResidentCreateFailure> startup_failure() const noexcept {
        startup_.wait();
        if (executor_ready_.sent())
            return {};
        if (!startup_failure_)
            std::terminate();
        return startup_failure_;
    }

    template <class Value, class Action> struct Pending {
        flux_foundry::inplace_t<Value> value;
        Action action;
        void operator()() noexcept {
            action(value.steal());
        }
    };
    template <class Value, class Action> static auto pending(Value value, Action action) noexcept {
        return Pending<Value, Action>{flux_foundry::inplace_t<Value>(transfer::move(value)),
                                      transfer::move(action)};
    }
    template <class Deliver> static flux_foundry::task_wrapper_sbo ingress_task(Deliver deliver) {
        using Task = flux_foundry::task_wrapper_sbo;
        static_assert(std::is_nothrow_move_constructible_v<Deliver>);
        if constexpr (sizeof(Deliver) <= Task::sbo_size && alignof(Deliver) <= Task::align)
            return Task{transfer::move(deliver)};
        else {
            auto held = storage::try_owner<Deliver>(transfer::move(deliver));
            if (!held)
                return {};
            return Task{[held = transfer::move(held)]() noexcept { (*held)(); }};
        }
    }

    Enqueue post(Event event) {
        if (!valid(&event))
            return Enqueue::invalid;
        if (std::holds_alternative<UserInput>(event))
            return post_user_sync(std::get<UserInput>(transfer::move(event)));
        if (closing_.sent())
            return Enqueue::closed;
        if (!reserve_event())
            return Enqueue::full;
        auto task = ingress_task(pending(transfer::move(event), [this](Event value) noexcept {
            ingest(transfer::move(value));
        }));
        return enqueue_event(transfer::move(task));
    }

    Enqueue post_registered_user(std::string id, std::uint64_t reference) {
        if (id.empty() || !reference)
            return Enqueue::invalid;
        return post_user_sync(
            UserInput{transfer::move(id), std::nullopt, std::to_string(reference)});
    }

    Enqueue post_registered_body(history::RegisteredBody body, std::uint64_t reference) {
        if (!body || body->event_id.empty() || !reference)
            return Enqueue::invalid;
        return post_user_sync(UserInput{body->event_id, std::nullopt, std::to_string(reference),
                                        transfer::move(body)});
    }

    bool reserve_event() noexcept {
        return events_in_flight_.acquire();
    }
    Enqueue enqueue_event(flux_foundry::task_wrapper_sbo task) noexcept {
        if (!task) {
            events_in_flight_.release();
            return Enqueue::full;
        }
        // Resident creation publishes the executor before returning. A cold
        // startup failure must still refuse without transferring the command.
        if (!executor_ready_.sent() && active_owner_ != this)
            startup_.wait();
        if (!loop_done_.sent() && executor_ && executor_->enqueue(transfer::move(task)))
            return Enqueue::queued;
        events_in_flight_.release();
        return closing_.sent() ? Enqueue::closed : Enqueue::full;
    }
    Enqueue admit_user(std::string_view identity) {
        if (closing_.sent())
            return Enqueue::closed;
        if (user_identities_.contains(identity))
            return Enqueue::duplicate;
        if (pending_users_ >= limits_.queued_users)
            return Enqueue::full;
        user_identities_.emplace(identity);
        ++pending_users_;
        return Enqueue::queued;
    }
    void rollback_user(std::string const* identity) noexcept {
        release_user_identity(identity);
        pending_users_ -= 1;
    }
    AdmissionSubmission post_user_async(UserInput input,
                                        ReceiptSink<UserAdmissionReceipt> receive) {
        if (!receive || !valid_user(&input))
            return AdmissionSubmission::invalid;
        if (closing_.sent())
            return AdmissionSubmission::closed;
        if (!reserve_event())
            return AdmissionSubmission::full;
        auto task = ingress_task(
            pending(transfer::move(input),
                    [this, receive = transfer::move(receive)](UserInput input) noexcept {
                        auto outcome = admit_user(input.message_id);
                        auto delivered = receive(UserAdmissionReceipt{outcome});
                        if (delivered != ReceiptDelivery::delivered) {
                            if (outcome == Enqueue::queued)
                                rollback_user(&input.message_id);
                            unresolved_.push_back({FaultKind::transport, Extent::not_applied,
                                                   "user admission receipt receiver refused"});
                        }
                        if (outcome == Enqueue::queued && delivered == ReceiptDelivery::delivered) {
                            ingest(Event(transfer::move(input)));
                            return;
                        }
                        events_in_flight_.release();
                        // A refused user did not free any actual user capacity. Do not
                        // advance the retry epoch and spin a blocked owner dispatch.
                        after_item();
                    }));
        auto result = enqueue_event(transfer::move(task));
        return result == Enqueue::queued   ? AdmissionSubmission::queued
               : result == Enqueue::closed ? AdmissionSubmission::closed
                                           : AdmissionSubmission::full;
    }
    Enqueue post_user_sync(UserInput input) {
        if (!valid_user(&input))
            return Enqueue::invalid;
        // An owner-local compatibility callback must never wait on its own
        // executor. Reserve the same identity and enqueue the actual ingress.
        if (active_owner_ == this) {
            auto result = admit_user(input.message_id);
            if (result != Enqueue::queued)
                return result;
            if (!reserve_event()) {
                rollback_user(&input.message_id);
                return Enqueue::full;
            }
            auto identity = input.message_id;
            auto task =
                ingress_task(pending(transfer::move(input), [this](UserInput value) noexcept {
                    ingest(Event(transfer::move(value)));
                }));
            result = enqueue_event(transfer::move(task));
            if (result != Enqueue::queued)
                rollback_user(&identity);
            return result;
        }
        // Legacy synchronous callers wait only at the outer boundary; the
        // FF owner never shares or waits on the producer's identity registry.
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return Enqueue::full;
        auto submitted =
            post_user_async(transfer::move(input),
                            ::pal::native_v1::ReceiptSink<::pal::native_v1::UserAdmissionReceipt>{
                                [this, ticket = *ticket](UserAdmissionReceipt value) noexcept {
                                    replies_.complete(ticket, value.outcome);
                                }});
        if (submitted != AdmissionSubmission::queued) {
            replies_.refuse(*ticket);
            return submitted == AdmissionSubmission::closed    ? Enqueue::closed
                   : submitted == AdmissionSubmission::invalid ? Enqueue::invalid
                                                               : Enqueue::full;
        }
        return replies_.take<Enqueue>(*ticket);
    }

    bool notify_sources() {
        if (!has_work_ || closing_.sent())
            return false;
        if (!executor_ready_.sent() && active_owner_ != this)
            startup_.wait();
        if (loop_done_.sent())
            return false;
        if (!owner_wake_pending_.try_notify())
            return true;
        flux_foundry::task_wrapper_sbo task{[this]() noexcept {
            owner_wake_pending_.reset();
            sources_dirty_ = true;
            owner_retry_ready();
            after_item();
        }};
        if (!executor_ || !executor_->enqueue(transfer::move(task))) {
            owner_wake_pending_.reset();
            if (!closing_.sent() && !loop_done_.sent())
                std::terminate();
            return false;
        }
        return true;
    }

    Enqueue post_owner_event(OwnerEventRef ref) {
        if (!has_work_ || !valid_owner_ref(ref))
            return Enqueue::invalid;
        if (closing_.sent())
            return Enqueue::closed;
        if (!reserve_owner_capacity(1))
            return Enqueue::full;
        if (ref.kind == OwnerEventKind::user) {
            if (!owner_users_pending_.acquire())
                std::terminate();
        }
        if (!executor_ready_.sent() && active_owner_ != this)
            startup_.wait();
        flux_foundry::task_wrapper_sbo task{[this, ref]() noexcept {
            // The direct producer already counted this pending raw user.
            enqueue_transferred_owner(ref, true);
            after_item();
        }};
        if (loop_done_.sent() || !executor_ || !executor_->enqueue(transfer::move(task))) {
            release_owner_capacity(1);
            if (ref.kind == OwnerEventKind::user)
                owner_users_pending_.release();
            return closing_.sent() || loop_done_.sent() ? Enqueue::closed : Enqueue::full;
        }
        return Enqueue::queued;
    }

    Enqueue release_control(ControlRelease release) {
        if (!valid_control(release.owner) || !release.receive ||
            (release.reset_committed && release.owner.kind != ControlWorkKind::reset))
            return Enqueue::invalid;
        bool const temporary = release.owner.kind == ControlWorkKind::temporary_turn;
        // Claims are published before granting the receiver its authority.
        // Read the same coherent view instead of publishing a second identity.
        auto identity = view_.read(
            [temporary](auto slot) -> std::uint64_t {
                auto held =
                    temporary ? slot->value().view.temporary_hold : slot->value().view.control_hold;
                return held ? held->reference : 0;
            },
            std::uint64_t{});
        auto* pending = &(temporary ? temporary_release_pending_ : control_release_pending_);
        if (identity != release.owner.reference)
            return Enqueue::invalid;
        if (!pending->try_notify())
            return Enqueue::full;
        auto held =
            storage::try_owner<flux_foundry::inplace_t<ControlRelease>>(transfer::move(release));
        if (!held) {
            pending->reset();
            return Enqueue::full;
        };
        flux_foundry::task_wrapper_sbo task{
            [this, temporary, held = transfer::move(held)]() noexcept {
                reduce_control_release(held->steal());
                (temporary ? temporary_release_pending_ : control_release_pending_).reset();
                after_item();
            }};
        if (!executor_ || !executor_->enqueue(transfer::move(task))) {
            pending->reset();
            return loop_done_.sent() ? Enqueue::closed : Enqueue::full;
        }
        return Enqueue::queued;
    }

    bool withdraw_control_claim(std::uint64_t reference) {
        if (!reference || closing_.sent())
            return false;
        if (!executor_ready_.sent() && active_owner_ != this)
            startup_.wait();
        if (loop_done_.sent() || !control_withdraw_pending_.try_notify())
            return false;
        flux_foundry::task_wrapper_sbo task{[this, reference]() noexcept {
            control_withdraw_pending_.reset();
            if (pending_reset_claim_ && pending_reset_claim_->owner.reference == reference)
                refuse_pending_reset(ControlUnavailable::cancelled);
            after_item();
        }};
        if (!executor_ || !executor_->enqueue(transfer::move(task))) {
            control_withdraw_pending_.reset();
            return false;
        }
        return true;
    }

    void abandon_control_owner() {
        if (!control_owner_abandoned_.try_notify())
            return;
        request_stop();
        if (loop_done_.sent())
            return;
        flux_foundry::task_wrapper_sbo task{[this]() noexcept { after_item(); }};
        // A hold prevents ordinary shutdown from closing the executor; if
        // the close gate has already stopped it there is no retained hold.
        if (executor_)
            (void)executor_->enqueue(transfer::move(task));
    }

    using Credits = detail::LaneCredits<jacquard::LaneCredits::kPayloadMask>;
    enum class TimerIngress { admit, cancel };
    Credits* timer_credits(TimerIngress ingress) noexcept {
        return ingress == TimerIngress::admit ? &timer_admissions_in_flight_
                                              : &timer_cancels_in_flight_;
    }
    template <class F>
    AdmissionSubmission enqueue_timer_command(F fn, TimerIngress ingress) noexcept {
        if (loop_done_.sent())
            return AdmissionSubmission::closed;
        if (!timer_credits(ingress)->acquire())
            return AdmissionSubmission::full;
        auto task = ingress_task(pending(transfer::move(fn), [this, ingress](F fn) noexcept {
            timer_credits(ingress)->release();
            fn();
        }));
        if (task && executor_ready_.sent() && executor_ && executor_->enqueue(transfer::move(task)))
            return AdmissionSubmission::queued;
        timer_credits(ingress)->release();
        return closing_.sent() ? AdmissionSubmission::closed : AdmissionSubmission::full;
    }
    static std::optional<std::uint64_t> expiry(TimerOffer const* offer) noexcept {
        auto now = uv_hrtime();
        if (!offer->identity || !offer->receive ||
            offer->delay_ms >
                (std::numeric_limits<std::uint64_t>::max() - now) / kNanosecondsPerMillisecond)
            return {};
        return now + offer->delay_ms * kNanosecondsPerMillisecond;
    }
    Enqueue stage_timer(TimerOffer offer, std::uint64_t expires) {
        if (closing_.sent() || loop_done_.sent())
            return Enqueue::closed;
        if (offer.identity <= last_timer_id_)
            return Enqueue::invalid;
        if (timers_.size() >= limits_.queued_events)
            return Enqueue::full;
        auto id = offer.identity;
        if (!timers_.try_emplace(id, transfer::move(offer), expires).second)
            std::terminate();
        return Enqueue::queued;
    }
    AdmissionSubmission schedule_timer_async(TimerOffer offer,
                                             ReceiptSink<TimerAdmissionReceipt> receive) {
        auto expires = expiry(&offer);
        if (!receive || !expires)
            return AdmissionSubmission::invalid;
        if (closing_.sent())
            return AdmissionSubmission::closed;
        auto admit = [this, expires = *expires,
                      receive = transfer::move(receive)](TimerOffer offer) noexcept {
            auto id = offer.identity;
            auto outcome = stage_timer(transfer::move(offer), expires);
            auto previous = last_timer_id_;
            if (outcome == Enqueue::queued)
                last_timer_id_ = id;
            if (receive(TimerAdmissionReceipt{outcome}) != ReceiptDelivery::delivered) {
                if (outcome == Enqueue::queued) {
                    timers_.erase(id);
                    if (last_timer_id_ == id)
                        last_timer_id_ = previous;
                }
                unresolved_.push_back({FaultKind::transport, Extent::not_applied,
                                       "timer admission receiver refused"});
            } else if (outcome == Enqueue::queued)
                arm_timer(id);
            after_item();
        };
        return enqueue_timer_command(pending(transfer::move(offer), transfer::move(admit)),
                                     TimerIngress::admit);
    }
    Enqueue schedule_timer(TimerOffer offer) {
        auto expires = expiry(&offer);
        if (!expires)
            return Enqueue::invalid;
        if (active_owner_ == this) {
            auto id = offer.identity;
            auto time = *expires;
            auto outcome = stage_timer(transfer::move(offer), time);
            if (outcome != Enqueue::queued)
                return outcome;
            flux_foundry::task_wrapper_sbo task{[this, id]() noexcept {
                arm_timer(id);
                after_item();
            }};
            if (!executor_ || !executor_->enqueue(transfer::move(task))) {
                timers_.erase(id);
                return closing_.sent() ? Enqueue::closed : Enqueue::full;
            }
            last_timer_id_ = id;
            return Enqueue::queued;
        }
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return Enqueue::full;
        auto submitted = schedule_timer_async(
            transfer::move(offer),
            ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerAdmissionReceipt>{
                [this, ticket = *ticket](TimerAdmissionReceipt value) noexcept {
                    replies_.complete(ticket, value.outcome);
                }});
        if (submitted != AdmissionSubmission::queued) {
            replies_.refuse(*ticket);
            return submitted == AdmissionSubmission::closed    ? Enqueue::closed
                   : submitted == AdmissionSubmission::invalid ? Enqueue::invalid
                                                               : Enqueue::full;
        }
        return replies_.take<Enqueue>(*ticket);
    }
    bool cancel_timer_owner(std::uint64_t identity) {
        auto it = timers_.find(identity);
        if (it == timers_.end())
            return false;
        if (std::exchange(it->second.cancelled, true))
            return true;
        if (!closing_.sent() && !std::exchange(timer_cancel_tick_, true)) {
            flux_foundry::task_wrapper_sbo task{[this]() noexcept {
                timer_cancel_tick_ = false;
                prune_cancelled_timers();
                after_item();
            }};
            if (!executor_ || !executor_->enqueue(transfer::move(task))) {
                timer_cancel_tick_ = false;
                if (!closing_.sent())
                    std::terminate();
            }
        }
        return true;
    }
    AdmissionSubmission cancel_timer_async(std::uint64_t identity,
                                           ReceiptSink<TimerCancellationReceipt> receive) {
        if (!identity || !receive)
            return AdmissionSubmission::invalid;
        return enqueue_timer_command(
            [this, identity, receive = transfer::move(receive)]() noexcept {
                auto accepted = cancel_timer_owner(identity);
                if (receive(TimerCancellationReceipt{accepted}) != ReceiptDelivery::delivered)
                    unresolved_.push_back({FaultKind::transport,
                                           accepted ? Extent::uncertain : Extent::not_applied,
                                           "timer cancellation receiver refused"});
                after_item();
            },
            TimerIngress::cancel);
    }
    bool cancel_timer(std::uint64_t identity) {
        if (active_owner_ == this)
            return cancel_timer_owner(identity);
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return false;
        auto submitted = cancel_timer_async(
            identity, ::pal::native_v1::ReceiptSink<::pal::native_v1::TimerCancellationReceipt>{
                          [this, ticket = *ticket](TimerCancellationReceipt value) noexcept {
                              replies_.complete(ticket, value.accepted);
                          }});
        if (submitted != AdmissionSubmission::queued) {
            replies_.refuse(*ticket);
            return false;
        }
        return replies_.take<bool>(*ticket);
    }

    std::uint64_t admission_revision() const noexcept {
        return view_.read([](auto slot) { return slot->value().view.admission_revision; },
                          std::uint64_t{0});
    }

    View view() const {
        return view_.read([](auto slot) { return slot->value().view; }, View{});
    }
    ControlFacts control_facts() const noexcept {
        return view_.read([](auto slot) { return slot->value().control; }, ControlFacts{});
    }
    std::optional<Lease> active_owner() const {
        return view_.read([](auto slot) { return slot->value().active_owner(); },
                          std::optional<Lease>{});
    }
    std::optional<ControlLease> control_hold() const noexcept {
        return view_.read([](auto slot) { return slot->value().view.control_hold; },
                          std::optional<ControlLease>{});
    }

    // Idempotent quiescence: stop ingress, finish or abort the owned turn, join the
    // loop and report what stayed unresolved.
    void request_stop() {
        if (!closing_.try_notify())
            return;
        if (worker_started_) {
            if (!executor_ready_.sent() && active_owner_ != this)
                startup_.wait();
            // One tick so an idle loop observes the close and can finish; the close
            // itself stays on the loop thread and is idempotent.
            while (!loop_done_.sent()) {
                flux_foundry::task_wrapper_sbo tick{[this]() noexcept { after_item(); }};
                if (executor_ && executor_->enqueue(transfer::move(tick)))
                    break;
                std::this_thread::yield();
            }
        }
    }

    Drain join() {
        // A thread ID is no longer an identity after join. In particular,
        // a later GC worker can reuse its value. Only the active owner thread has
        // this thread-local identity; no dereference or cross-thread borrow.
        if (active_owner_ == this) {
            auto refused = drain();
            refused.clean = false;
            refused.unresolved.push_back({FaultKind::unavailable, Extent::not_applied,
                                          "resident cannot join its own owner loop"});
            return refused;
        }
        // Exactly one external caller consumes the physical join capability.
        // Concurrent callers observe the published immutable final drain.
        if (join_claimed_.try_notify()) {
            request_stop();
            if (foreground_ && worker_started_)
                (*foreground_)->join();
            if (worker_) {
                if (uv_thread_join(&*worker_) != 0)
                    std::terminate();
                worker_.reset();
            }
            if (receipt_route_)
                receipt_route_->close();
            ports_.reset();
            join_finished_.count_down();
        } else
            join_finished_.wait();
        if (final_drain_)
            return *final_drain_;
        return drain();
    }

    void release_user_identity(std::string const* identity) {
        user_identities_.erase(*identity);
    }

  private:
    struct TimerPhase final : jacquard::TimerTransferPhase::Machine<TimerPhase> {
        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(TimerPhase::validate_rulebook());
    using TimerState = TimerPhase::State;
    using TimerEvent = TimerPhase::Event;
    struct Deadline {
        TimerOffer offer;
        std::uint64_t expires;
        bool cancelled = false;
        // Owning command moves the record into the owner relation. Only this
        // lane reads or changes cancellation and the generated receipt phase.
        TimerPhase phase;
        template <TimerEvent E> void advance() noexcept {
            if (!phase.template dispatch<E>())
                std::terminate();
        }
        Deadline(TimerOffer request, std::uint64_t time)
            : offer(transfer::move(request)), expires(time) {}
    };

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
        std::variant<std::monostate, Point, PreflightResult, Merged, Generate::Result, AcceptResult,
                     RecordedResult, Reply::Result, CloseReceipt, UpdatePresented, Compact::Result>
            value;
    };

    // The stage is generated from one Jacquard relation; effect payloads
    // and acceptance guards are checked by the FF turn owner.
    struct ProgramPhase final : jacquard::TurnProgramPhase::Machine<ProgramPhase> {
        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(ProgramPhase::validate_rulebook());
    using Stage = ProgramPhase::State;
    using ProgramEvent = ProgramPhase::Event;

    struct LoopMode final : jacquard::ToolLoopMode::Machine<LoopMode> {
        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
        RoundMode mode() const noexcept {
            return state() == State::Finalization ? RoundMode::finalization : RoundMode::ordinary;
        }
        void finalize() noexcept {
            if (state() == State::Looping && !dispatch<Event::Finalize>())
                std::terminate();
        }
    };
    static_assert(LoopMode::validate_rulebook());
    struct Program {
        // An explicit constructor avoids querying an implicit nested aggregate's
        // default-constructibility while the enclosing State is incomplete.
        Program(Lease owner, std::variant<UserInput, BackgroundInput> initial,
                ReceiptSink<BackgroundReceipt> receipt) noexcept
            : lease(transfer::move(owner)), opening(transfer::move(initial)),
              background_receipt(transfer::move(receipt)) {}
        Lease lease;
        std::variant<UserInput, BackgroundInput> opening;
        ReceiptSink<BackgroundReceipt> background_receipt;
        std::uint64_t round = 1;
        ProgramPhase stage;
        LoopMode loop_mode;
        template <ProgramEvent E> void advance() noexcept {
            if (!stage.template dispatch<E>())
                std::terminate();
        }
        bool closing() const noexcept {
            return stage.state() == Stage::Close || stage.state() == Stage::Released;
        }
        bool published = false; // Accept confirmed: the contribution is canonical L1
        bool stop_latched = false;
        bool stop_pending = false; // interrupt observed while a pre-accept effect was in flight
        bool injected = false;     // one bounded interjection fold per round
        bool sealing_answer = false;
        unsigned compaction_generations = 0;
        std::optional<NeedsCompaction> compaction_budget;
        std::optional<DraftRef> draft;
        std::optional<Batch> batch;
        std::size_t next_call = 0;
        std::uint64_t tool_sequence = 0;
        std::optional<TextRef> final_text;
        ExitKind exit = ExitKind::completed;
        std::string exit_reason;
    };

    // ---- turn ingress shared with producers ----
    detail::Notification closing_;
    std::latch join_finished_{1};
    detail::Notification executor_ready_;
    detail::Notification loop_done_;
    // Posted events not yet reduced; their own quota, so the executor ring never has to
    // reject an event for a reason the caller cannot see.
    Credits events_in_flight_;
    std::size_t pending_users_ = 0; // owner only
    // Owner-only identity relation spans the admitted ready FIFO and live
    // chat lease. Producers submit owning commands, not table aliases.
    std::set<std::string, std::less<>> user_identities_;
    ::pal::native_v1::detail::PublishedSlots<PublishedView> view_;
    ::pal::native_v1::detail::BlockingReplies<256, 16> replies_;
    // Deadline identity registration is separate from turn admission. The
    // registry owns an accepted timer until its only receipt is emitted.
    std::map<std::uint64_t, Deadline> timers_;
    std::uint64_t last_timer_id_ = 0;
    bool timer_cancel_tick_ = false;
    Credits timer_admissions_in_flight_, timer_cancels_in_flight_;
    Credits owner_reserved_;
    Credits owner_users_pending_;
    detail::Notification owner_wake_pending_;
    detail::Notification control_release_pending_;
    detail::Notification temporary_release_pending_;
    detail::Notification control_withdraw_pending_;
    detail::Notification control_owner_abandoned_;

    Limits const limits_;
    const bool has_work_;
    std::optional<ResidentPorts> ports_;
    flux_foundry::lite_ptr<ReceiptRoute> receipt_route_;
    bool service_shutdown_ = false;
    // Set only on the owner stack. A queued receipt resolves its destination
    // here, after FF has delivered it to this very loop.
    inline static thread_local State* active_owner_ = nullptr;
    detail::Notification join_claimed_;
    std::optional<ForegroundPin> foreground_;
    std::optional<uv_thread_t> worker_; // single externally consumed join capability
    std::latch startup_{1};
    std::optional<ResidentCreateFailure> startup_failure_; // published by startup latch
    bool worker_started_ = false;                          // immutable startup receipt

    // Only the FF owner reads or mutates the ready FIFO.
    std::deque<UserInput> users_;

    // One caller-owned libuv loop; uv_run and the executor live on worker_ only. The
    // executor is engaged on that thread and never reset: after the loop closed its
    // handle a destructor close() is already a no-op, while resetting it earlier would
    // race a producer's dispatch.
    uv_loop_t loop_{};
    std::optional<LoopQueue> executor_;
    std::optional<Drain> final_drain_;
    uv_timer_t deadline_timer_{};
    bool timer_initialized_ = false;
    bool timer_shutdown_ = false;
    bool timer_due_tick_ = false;
    std::optional<std::uint64_t> armed_deadline_;
    std::set<std::pair<std::uint64_t, std::uint64_t>> deadlines_;

    struct DueTimer {
        std::uint64_t identity;
    };
    using OwnerQueueItem = std::variant<OwnerEventRef, DueTimer>;
    using OwnerOperation = std::variant<ScanSources, DispatchOwnerEvent, RunTimerCallback>;
    struct ActiveOwnerWork {
        std::uint64_t attempt;
        OwnerOperation operation;
        std::size_t reserved;
        std::uint64_t retry_epoch;
        // A control dispatch selected after source discovery is ordered before
        // producer notifications arriving during that exact dispatch.
        bool ordered_control;
    };
    std::deque<OwnerQueueItem> owner_queue_;
    std::set<std::uint64_t> owned_event_refs_;
    std::optional<ActiveOwnerWork> owner_active_;
    std::uint64_t owner_attempt_ = 0;
    std::uint64_t owner_retry_epoch_ = 0;
    bool sources_dirty_ = false;
    bool sources_more_ = false;
    bool unscanned_users_possible_ = false;
    bool owner_user_blocked_ = false;
    bool owner_port_blocked_ = false;
    std::optional<ControlLease> control_hold_;
    std::optional<ControlLease> temporary_hold_;
    std::optional<ControlOffer> pending_reset_claim_;
    std::uint64_t last_control_identity_ = 0;
    bool control_uncertain_ = false;
    bool serving_ = true;

    // ---- owner-loop state: written only by run() ----
    Phase phase_{Idle{}};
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
    static bool valid_user(UserInput const* value) {
        if (value->message_id.empty())
            return false;
        if (value->human_body)
            return !value->text && !value->body && !value->binding.empty();
        return (value->text || !value->binding.empty()) &&
               (!value->body || (!value->text && value->body->event_id == value->message_id));
    }
    static bool valid(Event const* event) {
        return transfer::inspect(event, [](auto const* value) {
            using T = std::remove_cv_t<std::remove_pointer_t<decltype(value)>>;
            if constexpr (std::is_same_v<T, UserInput>) {
                return valid_user(value);
            } else if constexpr (std::is_same_v<T, Barrier>) {
                return !value->name.empty();
            } else if constexpr (std::is_same_v<T, BackgroundOffer>) {
                return !value->input.turn_id.empty() && value->input.reference != 0 &&
                       bool(value->receive);
            } else if constexpr (std::is_same_v<T, ControlOffer>) {
                return valid_control(value->owner) && bool(value->receive);
            } else if constexpr (std::is_same_v<T, SetServing>) {
                return true;
            } else {
                return !value->owner.turn_id.empty() && value->owner.generation != 0;
            }
        });
    }

    static bool valid_control(ControlLease const lease) {
        return lease.reference && (lease.kind == ControlWorkKind::idle_operation ||
                                   lease.kind == ControlWorkKind::context_change ||
                                   lease.kind == ControlWorkKind::memory_maintenance ||
                                   lease.kind == ControlWorkKind::reset ||
                                   lease.kind == ControlWorkKind::temporary_turn);
    }

    // ---- observation ----
    template <Mark M, class Subject, class Status>
    void emit(TraceEvent<M, Subject, Status> event, std::optional<std::uint64_t> round) {
        emit(transfer::move(event), round, {});
    }
    template <Mark M, class Subject, class Status>
    void emit(TraceEvent<M, Subject, Status> event, std::optional<std::uint64_t> round,
              std::string detail) {
        ports_->observer->observe(
            Trace{TraceObservation{transfer::move(event)}, round, transfer::move(detail)});
    }

    std::optional<std::uint64_t> round_for(TraceOp op) const {
        if (!program_)
            return std::nullopt;
        if (op == TraceOp::open || op == TraceOp::close_turn)
            return std::nullopt;
        return program_->round;
    }

    void emit_queued(std::string const message_id) {
        emit(TraceEvent<Mark::queued_user, std::monostate, std::string>{std::monostate{},
                                                                        message_id},
             std::nullopt);
    }

    void emit_reserved(Lease const lease) {
        emit(TraceEvent<Mark::reserved, Lease>{lease, std::monostate{}}, std::nullopt);
    }

    void emit_refused(Admission reason) {
        emit_refused(reason, TurnKind::chat);
    }
    void emit_refused(Admission reason, TurnKind kind) {
        // The blocker is never the subject of the refusal.
        emit(
            TraceEvent<Mark::admission_refused, std::monostate, AdmissionDenied>{
                std::monostate{}, AdmissionDenied{kind, reason}},
            std::nullopt, admission_name(reason));
    }

    void emit_submitted(Ticket const* ticket, TraceOp op) {
        emit(TraceEvent<Mark::effect_submitted, TraceEffect>{TraceEffect{*ticket, op},
                                                             std::monostate{}},
             round_for(op));
    }

    void emit_rejected(Ticket const* ticket, TraceOp op, Enqueue result) {
        emit(TraceEvent<Mark::effect_rejected, TraceEffect, Enqueue>{TraceEffect{*ticket, op},
                                                                     result},
             round_for(op), std::string(op_name(op)) + " rejected at submit");
    }

    void emit_completed(Ticket const* ticket, TraceOp op, CompletionCode code) {
        emit(
            TraceEvent<Mark::effect_completed, TraceEffect, CompletionCode>{
                TraceEffect{*ticket, op}, transfer::move(code)},
            round_for(op));
    }

    void emit_failure(TraceIdentity identity, FaultKind kind, Extent extent,
                      std::optional<std::uint64_t> round, std::string detail) {
        emit(TraceEvent<Mark::failure, TraceIdentity, FailureCode>{transfer::move(identity),
                                                                   FailureCode{kind, extent}},
             round, transfer::move(detail));
    }

    bool emit_point(Ticket const* ticket, TraceOp op, Persistence persistence) {
        if (persistence == Persistence::not_required) {
            if (!ports_->effects->requires_persistence())
                return true;
            unresolved_.push_back({FaultKind::schema, Extent::uncertain,
                                   "persistent session omitted its checkpoint disposition"});
            emit_failure(TraceEffect{*ticket, op}, FaultKind::schema, Extent::uncertain,
                         round_for(op), "persistent session omitted its checkpoint disposition");
            finish_program(ExitKind::aborted, "invalid_persistence_disposition");
            return false;
        }
        if (persistence == Persistence::saved) {
            emit(TraceEvent<Mark::point_saved, TraceEffect>{TraceEffect{*ticket, op},
                                                            std::monostate{}},
                 round_for(op));
        } else {
            emit(TraceEvent<Mark::point_degraded, TraceEffect>{TraceEffect{*ticket, op},
                                                               std::monostate{}},
                 round_for(op));
        }
        return true;
    }

    void emit_stale(TraceIdentity presented, Reduction attempted, TraceIdentity expected,
                    ObservedPhase phase, std::string detail) {
        emit(
            TraceEvent<Mark::stale, TraceIdentity, RejectedReduction>{
                transfer::move(presented),
                RejectedReduction{attempted, transfer::move(expected), phase}},
            std::nullopt, transfer::move(detail));
    }

    void emit_illegal(TraceIdentity presented, Reduction attempted, TraceIdentity expected,
                      ObservedPhase phase, std::string detail) {
        emit(
            TraceEvent<Mark::illegal, TraceIdentity, RejectedReduction>{
                transfer::move(presented),
                RejectedReduction{attempted, transfer::move(expected), phase}},
            std::nullopt, transfer::move(detail));
    }

    TraceIdentity expected_identity() const {
        if (outstanding_)
            return TraceEffect{outstanding_->ticket, outstanding_->op};
        if (program_)
            return program_->lease;
        return std::monostate{};
    }

    UserInput pop_user() {
        UserInput input = std::exchange(users_.front(), {});
        users_.pop_front();
        pending_users_ -= 1;
        owner_retry_ready();
        return input;
    }

    std::vector<UserInput> user_prefix(std::size_t limit) {
        std::size_t const count = std::min(limit, users_.size());
        return std::vector<UserInput>(users_.begin(),
                                      users_.begin() + static_cast<std::ptrdiff_t>(count));
    }

    void drop_users(std::size_t count) {
        count = std::min(count, users_.size());
        if (!count)
            return;
        for (std::size_t i = 0; i < count; ++i)
            user_identities_.erase(users_[i].message_id);
        pending_users_ -= count;
        users_.erase(users_.begin(), users_.begin() + static_cast<std::ptrdiff_t>(count));
        owner_retry_ready();
    }

    View current_view() {
        View view{.phase = phase_,
                  .barriers = barriers_,
                  .control_hold = control_hold_,
                  .temporary_hold = temporary_hold_};
        view.serving = serving_;
        view.quiescing = closing_.sent();
        view.compaction_active =
            (program_ && program_->stage.state() == Stage::Compact) ||
            (control_hold_ && control_hold_->kind == ControlWorkKind::context_change);
        if (!serving_)
            view.barriers.insert("quiescing:startup");
        // The hold is not stored in the externally mutable barrier set.
        // A same-named toggle can neither acquire nor release its lease.
        if (control_hold_)
            view.barriers.insert(std::string(control_name(control_hold_->kind)));
        view.pending_users = pending_users_ + owner_users_pending_.used();
        view.other_work = other_work();
        view.pending_owner_events = owned_event_refs_.size();
        view.owner_work_active = owner_active_.has_value();
        view.source_scan_pending =
            sources_dirty_ || sources_more_ || unscanned_users_possible_ ||
            owner_wake_pending_.sent() ||
            (owner_active_ && std::holds_alternative<ScanSources>(owner_active_->operation));
        return view;
    }

    bool other_work() const {
        return pending_close_.has_value() || fence_.has_value() || control_uncertain_;
    }

    static bool same_view(View const* a, View const* b) {
        if (a->phase.index() != b->phase.index() || a->barriers != b->barriers ||
            a->pending_users != b->pending_users || a->other_work != b->other_work ||
            a->pending_owner_events != b->pending_owner_events ||
            a->owner_work_active != b->owner_work_active ||
            a->source_scan_pending != b->source_scan_pending || a->serving != b->serving ||
            a->quiescing != b->quiescing || a->compaction_active != b->compaction_active ||
            a->control_hold.has_value() != b->control_hold.has_value() ||
            a->temporary_hold.has_value() != b->temporary_hold.has_value())
            return false;
        if (a->control_hold && (a->control_hold->reference != b->control_hold->reference ||
                                a->control_hold->kind != b->control_hold->kind))
            return false;
        if (a->temporary_hold && (a->temporary_hold->reference != b->temporary_hold->reference ||
                                  a->temporary_hold->kind != b->temporary_hold->kind))
            return false;
        if (auto const* running = std::get_if<Running>(&a->phase))
            return same_lease(&running->owner, &(std::get<Running>(b->phase).owner));
        if (auto const* finishing = std::get_if<Finalizing>(&a->phase))
            return same_lease(&finishing->owner, &(std::get<Finalizing>(b->phase).owner));
        return true;
    }

    void publish_view() {
        auto next = current_view();
        auto revision = view_.read(
            [proposed = &next](auto slot) -> std::uint64_t {
                if (same_view(&slot->value().view, &*proposed))
                    return 0;
                if (slot->value().view.admission_revision ==
                    std::numeric_limits<std::uint64_t>::max())
                    std::terminate();
                return slot->value().view.admission_revision + 1;
            },
            std::uint64_t{1});
        if (revision) {
            next.admission_revision = revision;
            auto control = control_facts_for(&next);
            view_.publish(PublishedView{transfer::move(next), control});
        }
        ports_->observer->view_changed();
    }

    // ---- reductions ----
    bool apply(Reduction event, Lease const* lease) {
        auto const target = transition(observed_phase(&phase_), event);
        if (!target)
            return false;
        switch (*target) {
        case ObservedPhase::idle:
            phase_.emplace<Idle>();
            break;
        case ObservedPhase::running:
            phase_.emplace<Running>(*lease);
            break;
        case ObservedPhase::finalizing:
            phase_.emplace<Finalizing>(*lease);
            break;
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
        start_program(lease, transfer::move(opening));
    }

    void start_program(Lease const lease, std::variant<UserInput, BackgroundInput> opening) {
        start_program(lease, transfer::move(opening), {});
    }
    void start_program(Lease const lease, std::variant<UserInput, BackgroundInput> opening,
                       ReceiptSink<BackgroundReceipt> receive) {
        if (!apply(Reduction::admit, &lease)) {
            if (lease.kind == TurnKind::chat)
                release_user_identity(&lease.turn_id);
            emit_failure(std::monostate{}, FaultKind::unavailable, Extent::not_applied,
                         std::nullopt, "admission_transition_rejected");
            if (receive)
                notify_background(&receive,
                                  BackgroundRefused{BackgroundUnavailable::transition_rejected});
            return;
        }
        program_.emplace(lease, transfer::move(opening), transfer::move(receive));
        emit_reserved(lease);
        if (program_->background_receipt) {
            notify_background(&program_->background_receipt, BackgroundAdmitted{lease}, lease);
        }
    }

    void notify_background(ReceiptSink<BackgroundReceipt> const* receive,
                           BackgroundReceipt receipt) {
        notify_background(receive, transfer::move(receipt), std::monostate{});
    }
    void notify_background(ReceiptSink<BackgroundReceipt> const* receive, BackgroundReceipt receipt,
                           TraceIdentity owner) {
        if ((*receive)(transfer::move(receipt)) != ReceiptDelivery::delivered) {
            // A source violating its notification contract cannot interrupt
            // the reducer or silently release another lease.
            Fault fault{FaultKind::transport, Extent::uncertain,
                        "background receipt receiver failed"};
            unresolved_.push_back(fault);
            emit_failure(transfer::move(owner), fault.kind, fault.extent, std::nullopt,
                         fault.diagnostic);
        }
    }

    void admit_background(BackgroundOffer offer) {
        if (closing_.sent()) {
            notify_background(&offer.receive, BackgroundRefused{BackgroundUnavailable::closing});
            return;
        }
        auto reason = current_view().admission(TurnKind::background);
        // Before a producer scan settles, additional raw user work is
        // possible. This admission check is authoritative; the advisory
        // snapshot still allows a source's own prepare() to gather its event.
        if (reason == Admission::eligible && has_work_ &&
            (sources_dirty_ || unscanned_users_possible_ || owner_wake_pending_.sent() ||
             (owner_active_ && std::holds_alternative<ScanSources>(owner_active_->operation))))
            reason = Admission::user_priority;
        if (reason != Admission::eligible) {
            emit_refused(reason, TurnKind::background);
            notify_background(&offer.receive, BackgroundRefused{reason});
            return;
        }
        if (generation_ == std::numeric_limits<std::uint64_t>::max()) {
            emit_failure(std::monostate{}, FaultKind::unavailable, Extent::not_applied,
                         std::nullopt, "generation_exhausted");
            notify_background(&offer.receive,
                              BackgroundRefused{BackgroundUnavailable::generation_exhausted});
            return;
        }
        Lease const lease{offer.input.turn_id, TurnKind::background, ++generation_};
        auto receive = std::exchange(offer.receive, {});
        start_program(lease, transfer::move(offer).input, transfer::move(receive));
    }

    void latch_stop() {
        if (!program_ || program_->stop_latched)
            return;
        program_->stop_latched = true;
        program_->stop_pending = false;
        program_->exit = ExitKind::interrupted;
        program_->exit_reason.assign("interrupted");
        // Cancellation of an accepted contribution keeps its authority and moves the
        // phase to finalizing; only the matching receipt releases it.
        if (!apply(Reduction::cancel, &program_->lease))
            std::terminate();
        ports_->effects->stop_latched(program_->lease);
        emit(TraceEvent<Mark::stop_latched, Lease>{program_->lease, std::monostate{}}, std::nullopt,
             "stop_after_batch");
    }

    // Ends the program: the phase moves to finalizing and the close effect follows.
    void finish_program(ExitKind kind, std::string reason) {
        if (!program_ || program_->closing())
            return;
        program_->exit = kind;
        program_->exit_reason.assign(transfer::move(reason));
        program_->stop_pending = false;
        program_->advance<ProgramEvent::Finish>();
        emit(TraceEvent<Mark::program_finished, Lease, ExitKind>{program_->lease, kind},
             std::nullopt, program_->exit_reason);
        if (!apply(Reduction::program_finished, &program_->lease))
            std::terminate();
    }

    // The only release boundary: the matching joined task receipt.
    void release(Lease lease) {
        release(transfer::move(lease), std::nullopt);
    }
    void release(Lease lease, std::optional<CloseCode> close) {
        if (!program_ || !program_->closing() || !same_lease(&program_->lease, &lease) ||
            !apply(Reduction::task_finished, &lease))
            std::terminate();
        program_->advance<ProgramEvent::Release>();
        auto receive = std::exchange(program_->background_receipt, {});
        auto const exit = program_->exit;
        emit(TraceEvent<Mark::released, Lease>{lease, std::monostate{}}, std::nullopt);
        program_.reset();
        if (lease.kind == TurnKind::chat)
            release_user_identity(&lease.turn_id);
        if (has_work_) {
            sources_dirty_ = true;
            owner_retry_ready();
        }
        if (receive)
            notify_background(&receive, BackgroundEnded{lease, exit, transfer::move(close)}, lease);
    }

    void retain_close(PendingClose pending, std::optional<FaultKind> diagnostic) {
        CloseCode const code{MemoryStatus::pending, pending.point, diagnostic};
        TraceEffect const close_effect{pending.original, TraceOp::close_turn};
        emit(TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>{close_effect, code},
             std::nullopt, pending.reason);
        pending_close_.emplace(transfer::move(pending));
    }

    void reduce_event(Event event) {
        std::visit(
            [this](auto value) {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, UserInput>) {
                    users_.push_back(transfer::move(value));
                    emit_queued(users_.back().message_id);
                } else if constexpr (std::is_same_v<T, Interrupt>) {
                    interrupt(value.owner);
                } else if constexpr (std::is_same_v<T, Barrier>) {
                    // Barriers are orthogonal to phase and hold nothing else.
                    if (value.enabled)
                        barriers_.insert(value.name);
                    else
                        barriers_.erase(value.name);
                    if (has_work_) {
                        sources_dirty_ = true;
                        owner_retry_ready();
                    }
                } else if constexpr (std::is_same_v<T, BackgroundOffer>) {
                    admit_background(transfer::move(value));
                } else if constexpr (std::is_same_v<T, ControlOffer>) {
                    reduce_control_offer(transfer::move(value));
                } else if constexpr (std::is_same_v<T, SetServing>) {
                    serving_ = value.enabled;
                    if (serving_ && has_work_) {
                        sources_dirty_ = true;
                        owner_retry_ready();
                    }
                } else {
                    task_receipt(value.owner);
                }
            },
            transfer::move(event));
    }

    void interrupt(Lease const presented) {
        ObservedPhase const phase = observed_phase(&phase_);
        if (!program_ || phase == ObservedPhase::idle) {
            emit_stale(presented, Reduction::cancel, std::monostate{}, phase, "no_live_lease");
            return;
        }
        if (!same_lease(&presented, &program_->lease)) {
            emit_stale(presented, Reduction::cancel, program_->lease, phase, "stale_owner");
            return;
        }
        if (program_->closing() || program_->stop_latched)
            return; // repeated matching stop
        cooperative_stop();
    }

    // A normal stop: an accepted contribution keeps its authority and settles; an
    // unaccepted generation is cancelled and abandoned without a successor request.
    void cooperative_stop() {
        if (!program_)
            return;
        if (program_->published) {
            latch_stop();
            return;
        }
        program_->exit = ExitKind::interrupted;
        program_->exit_reason.assign("interrupted");
        if (outstanding_) {
            program_->stop_pending = true;
            if (outstanding_->op == TraceOp::accept)
                return; // decide on the publication receipt
            if (!outstanding_->cancel_requested) {
                outstanding_->cancel_requested = true;
                ports_->effects->cancel_generation(outstanding_->ticket);
            }
            return;
        }
        finish_program(ExitKind::interrupted, "interrupted");
    }

    void task_receipt(Lease const presented) {
        ObservedPhase const phase = observed_phase(&phase_);
        if (!program_ || phase == ObservedPhase::idle) {
            emit_stale(presented, Reduction::task_finished, std::monostate{}, phase,
                       "no_live_lease");
            return;
        }
        if (!same_lease(&presented, &program_->lease)) {
            emit_stale(presented, Reduction::task_finished, program_->lease, phase, "stale_owner");
            return;
        }
        // The loop emits its own matching receipt once both close stages are
        // consumed; an external one cannot shorten that obligation.
        emit_illegal(presented, Reduction::task_finished, program_->lease, phase,
                     "close_not_settled");
    }

    void reduce_completion(Completion done) {
        bool const awaited = outstanding_ && same_ticket(&outstanding_->ticket, &done.ticket) &&
                             outstanding_->op == done.op;
        if (!awaited) {
            emit_stale(TraceEffect{done.ticket, done.op}, Reduction::effect_completion,
                       expected_identity(), observed_phase(&phase_), "stale_receipt");
            return;
        }
        bool const cancelled = outstanding_->cancel_requested;
        outstanding_.reset();

        // All effect ports, not only Portal, must obey the setting captured
        // by this exact outstanding accept. A finalization batch is uncertain
        // publication evidence, never authority to execute another tool.
        if (!done.fault && program_) {
            if (done.op == TraceOp::accept &&
                program_->loop_mode.mode() == RoundMode::finalization &&
                std::holds_alternative<Batch>(std::get<AcceptResult>(done.value)))
                done.fault.emplace(Fault{FaultKind::schema, Extent::uncertain,
                                         "finalization cannot accept another tool batch"});
            else if (done.op == TraceOp::invoke) {
                auto const* recorded = &std::get<RecordedResult>(done.value);
                if (program_->next_call >= program_->batch->ordered_calls.size() ||
                    recorded->id.value != program_->batch->ordered_calls[program_->next_call].value)
                    done.fault.emplace(Fault{FaultKind::schema, Extent::uncertain,
                                             "recorded result does not match accepted call"});
                else if (recorded->advice != ToolLoopAdvice::continue_loop &&
                         recorded->advice != ToolLoopAdvice::finalize)
                    done.fault.emplace(
                        Fault{FaultKind::schema, Extent::uncertain, "invalid tool-loop advice"});
            }
        }
        CompletionCode code;
        if (done.fault) {
            code.emplace<FailureCode>(done.fault->kind, done.fault->extent);
        } else if (done.op == TraceOp::close_turn) {
            auto const* receipt = std::get_if<CloseReceipt>(&done.value);
            code.emplace<CloseCode>(memory_status(&receipt->memory), receipt->checkpoint,
                                    receipt->diagnostic
                                        ? std::optional<FaultKind>{receipt->diagnostic->kind}
                                        : std::nullopt);
        }
        emit_completed(&done.ticket, done.op, transfer::move(code));

        if (done.op == TraceOp::close_turn) {
            handle_close(&done.ticket, &(std::get<CloseReceipt>(done.value)));
            return;
        }
        if (done.fault) {
            handle_fault(done.op, &*done.fault, cancelled);
        } else {
            handle_success(&done);
        }
        // An interrupt that raced the terminal is decided by that terminal.
        if (program_ && program_->stop_pending && !program_->closing()) {
            finish_program(ExitKind::interrupted, "interrupted");
        }
    }

    void handle_success(Completion* done) {
        auto const* ticket = &done->ticket;
        TraceOp const op = done->op;
        switch (op) {
        case TraceOp::open: {
            if (!emit_point(ticket, op, std::get<Point>(done->value).persistence))
                break;
            program_->advance<ProgramEvent::Opened>();
            break;
        }
        case TraceOp::preflight: {
            auto const* result = &std::get<PreflightResult>(done->value);
            if (auto const* failure = std::get_if<TerminalFailure>(result)) {
                program_->final_text.emplace(failure->explanation);
                program_->advance<ProgramEvent::ReplyReady>();
                break;
            }
            if (auto* needed = std::get_if<NeedsCompaction>(result)) {
                prepare_compaction(ticket, op, *needed);
                break;
            }
            bool const chat = program_->lease.kind == TurnKind::chat;
            if (chat && program_->round >= 2 && !program_->injected && !users_.empty()) {
                program_->advance<ProgramEvent::InterjectReady>();
            } else {
                program_->advance<ProgramEvent::GenerateReady>();
            }
            break;
        }
        case TraceOp::interject: {
            Merged const merged = std::get<Merged>(done->value);
            emit(
                TraceEvent<Mark::safe_point, TraceEffect, Merged>{TraceEffect{*ticket, op}, merged},
                round_for(op));
            drop_users(merged.acknowledged_prefix);
            program_->injected = true;
            program_->advance<ProgramEvent::Interjected>(); // recompute once after the append
            break;
        }
        case TraceOp::generate: {
            auto const* result = &std::get<Generate::Result>(done->value);
            if (auto const* failure = std::get_if<TerminalFailure>(result)) {
                program_->final_text.emplace(failure->explanation);
                program_->advance<ProgramEvent::ReplyReady>();
            } else if (auto const* needed = std::get_if<NeedsCompaction>(result)) {
                if (!ports_->effects->supports_compaction()) {
                    prepare_compaction(ticket, op, *needed);
                    break;
                }
                // A completed provider attempt consumed its round index even
                // when no draft can be accepted. The next attempt is distinct.
                if (program_->round == std::numeric_limits<std::uint64_t>::max()) {
                    finish_program(ExitKind::aborted, "generation_exhausted");
                    break;
                }
                ++program_->round;
                program_->injected = false;
                prepare_compaction(ticket, op, *needed);
            } else {
                program_->draft.emplace(std::get<DraftRef>(*result));
                program_->advance<ProgramEvent::DraftReady>();
            }
            break;
        }
        case TraceOp::compact: {
            auto const* result = &std::get<Compact::Result>(done->value);
            if (auto const* refusal = std::get_if<CompactionRefused>(result)) {
                program_->final_text.emplace(refusal->explanation);
                program_->advance<ProgramEvent::ReplyReady>();
            } else if (std::holds_alternative<CompactionUnchanged>(*result)) {
                program_->advance<ProgramEvent::CompactUnchanged>();
            } else if (program_->compaction_generations >= 3) {
                unresolved_.push_back({FaultKind::schema, Extent::uncertain,
                                       "compaction installed after resident limit"});
                emit_failure(TraceEffect{*ticket, op}, FaultKind::schema, Extent::uncertain,
                             round_for(op), "compaction installed after resident limit");
                finish_program(ExitKind::aborted, "compaction_limit_violated");
            } else {
                ++program_->compaction_generations;
                program_->injected = false;
                // After installing a new LEFT, fold waiting chat input
                // into the fresh context before the next budget decision.
                if (program_->lease.kind == TurnKind::chat && !users_.empty())
                    program_->advance<ProgramEvent::InterjectReady>();
                else
                    program_->advance<ProgramEvent::CompactInstalled>();
            }
            break;
        }
        case TraceOp::accept: {
            emit(TraceEvent<Mark::batch_accepted, TraceEffect>{TraceEffect{*ticket, op},
                                                               std::monostate{}},
                 round_for(op));
            program_->published = true;
            if (program_->stop_pending)
                latch_stop();
            if (auto* batch = std::get_if<Batch>(&std::get<AcceptResult>(done->value))) {
                program_->batch.emplace(std::exchange(*batch, {}));
                program_->next_call = 0;
                if (std::holds_alternative<MidTextRef>(program_->batch->mid_text)) {
                    // A confirmed batch presents its continuing text once, before the
                    // first call; an accepted batch is not discarded by a stop.
                    program_->advance<ProgramEvent::UpdateReady>();
                } else {
                    if (program_->batch->ordered_calls.empty())
                        program_->advance<ProgramEvent::SealReady>();
                    else
                        program_->advance<ProgramEvent::CallsReady>();
                }
            } else {
                program_->final_text.emplace(std::exchange(
                    std::get<Answer>(std::get<AcceptResult>(done->value)).final_text, {}));
                program_->sealing_answer = true;
                program_->advance<ProgramEvent::SealReady>();
            }
            break;
        }
        case TraceOp::invoke: {
            RecordedResult const recorded = std::get<RecordedResult>(done->value);
            emit(
                TraceEvent<Mark::result_recorded, TraceEffect, RecordedResult>{
                    TraceEffect{*ticket, op}, recorded},
                round_for(op));
            if (recorded.advice == ToolLoopAdvice::finalize)
                program_->loop_mode.finalize();
            if (recorded.stop_after_batch)
                latch_stop();
            ++program_->next_call;
            ++program_->tool_sequence;
            if (program_->next_call < program_->batch->ordered_calls.size())
                program_->advance<ProgramEvent::CallsReady>();
            else
                program_->advance<ProgramEvent::SealReady>();
            break;
        }
        case TraceOp::seal_round: {
            if (!emit_point(ticket, op, std::get<Point>(done->value).persistence))
                break;
            if (program_->stop_latched) {
                finish_program(ExitKind::interrupted, "interrupted");
            } else if (program_->sealing_answer) {
                program_->advance<ProgramEvent::ReplyReady>();
            } else {
                if (program_->round == std::numeric_limits<std::uint64_t>::max()) {
                    finish_program(ExitKind::aborted, "generation_exhausted");
                    break;
                }
                ++program_->round;
                program_->published = false;
                program_->injected = false;
                program_->sealing_answer = false;
                program_->advance<ProgramEvent::NextRound>();
            }
            break;
        }
        case TraceOp::present_update: {
            // Local presentation only: not an outbox acceptance and no reply ID.
            if (program_->batch->ordered_calls.empty())
                program_->advance<ProgramEvent::SealReady>();
            else
                program_->advance<ProgramEvent::CallsReady>();
            break;
        }
        case TraceOp::reply: {
            auto const* result = &std::get<Reply::Result>(done->value);
            if (auto const* accepted = std::get_if<OutboxAccepted>(result))
                emit(
                    TraceEvent<Mark::local_reply_accepted, TraceEffect, OutboxAccepted>{
                        TraceEffect{*ticket, op}, *accepted},
                    round_for(op));
            else if (auto const* stream = std::get_if<StreamAccepted>(result))
                emit(
                    TraceEvent<Mark::terminal_stream_accepted, TraceEffect, StreamAccepted>{
                        TraceEffect{*ticket, op}, *stream},
                    round_for(op));
            else
                emit_failure(TraceEffect{*ticket, op}, FaultKind::outbox_rejected,
                             Extent::not_applied, round_for(op),
                             std::get<DeliveryRejected>(*result).diagnostic);
            // The L1 answer was already accepted and sealed. A known
            // refusal to present it is not a failed generation.
            finish_program(ExitKind::completed, "completed");
            break;
        }
        case TraceOp::close_turn:
            break; // handled before the success dispatch
        }
    }

    void prepare_compaction(Ticket const* ticket, TraceOp op, NeedsCompaction budget) {
        if (!ports_->effects->supports_compaction()) {
            emit_failure(TraceEffect{*ticket, op}, FaultKind::unsupported, Extent::not_applied,
                         round_for(op), "unsupported_compaction");
            finish_program(ExitKind::aborted, "unsupported_compaction");
            return;
        }
        program_->compaction_budget.emplace(budget);
        program_->advance<ProgramEvent::NeedsCompact>();
    }

    void handle_fault(TraceOp op, Fault const* fault, bool cancelled) {
        // A terminal whose extent is unknown stays reportable in Drain.
        if (fault->extent == Extent::uncertain)
            unresolved_.push_back(*fault);
        if (!program_)
            return;
        ExitKind kind = ExitKind::aborted;
        std::string reason = std::string("fault:") + fault_name(fault->kind) + ":" + op_name(op);
        if (cancelled || fault->kind == FaultKind::cancelled) {
            kind = ExitKind::interrupted;
            reason.assign("interrupted");
        }
        finish_program(kind, transfer::move(reason));
        // A missing/consumed background reference is a proved pre-open failure.
        // Do not ask the L1 owner to close an observation that it never opened.
        if (op == TraceOp::open && program_->lease.kind == TurnKind::background &&
            fault->extent == Extent::not_applied) {
            release(program_->lease);
        }
    }

    void handle_close(Ticket const* ticket, CloseReceipt const* receipt) {
        if (receipt->checkpoint == ClosePoint::saved) {
            emit(
                TraceEvent<Mark::point_saved, TraceEffect>{
                    TraceEffect{*ticket, TraceOp::close_turn}, std::monostate{}},
                std::nullopt);
        } else if (receipt->checkpoint == ClosePoint::degraded) {
            emit(
                TraceEvent<Mark::point_degraded, TraceEffect>{
                    TraceEffect{*ticket, TraceOp::close_turn}, std::monostate{}},
                std::nullopt);
        }
        std::optional<FaultKind> const diagnostic =
            receipt->diagnostic ? std::optional<FaultKind>{receipt->diagnostic->kind}
                                : std::nullopt;
        ExitKind const kind =
            pending_close_ ? pending_close_->kind : (program_ ? program_->exit : ExitKind::aborted);
        std::string const reason =
            pending_close_ ? pending_close_->reason
                           : (program_ ? program_->exit_reason : std::string{"close_rejected"});

        if (std::holds_alternative<MemoryClosed>(receipt->memory)) {
            pending_close_.reset();
        } else if (std::holds_alternative<ClosePending>(receipt->memory)) {
            retain_close(PendingClose{*ticket, kind, reason, receipt->checkpoint}, diagnostic);
        } else {
            // Unconfirmed is terminal for this session: the fence is never lifted.
            pending_close_.reset();
            fence_.emplace(UnconfirmedCloseResidue{
                *ticket, std::get<CloseUnconfirmed>(receipt->memory), receipt->checkpoint});
            emit(
                TraceEvent<Mark::cleanup_pending, TraceEffect, CloseCode>{
                    TraceEffect{*ticket, TraceOp::close_turn},
                    CloseCode{MemoryStatus::unconfirmed, receipt->checkpoint, diagnostic}},
                std::nullopt, std::get<CloseUnconfirmed>(receipt->memory).reason);
        }
        if (program_ && program_->closing()) {
            release(program_->lease,
                    CloseCode{memory_status(&receipt->memory), receipt->checkpoint, diagnostic});
        }
    }

    // ---- effect submission ----
    Ticket next_ticket() {
        return Ticket{program_->lease, next_sequence_++};
    }

    template <class Op> Enqueue dispatch(Ticket const ticket, Op input, TraceOp op) {
        Request<Op> request{ticket, transfer::move(input),
                            [route = receipt_route_, ticket, op](Terminal<Op> terminal) noexcept {
                                route->send(&State::deliver<Op>, ticket, op,
                                            transfer::move(terminal));
                            }};
        Enqueue const result = ports_->effects->submit(Effect{transfer::move(request)});
        if (result == Enqueue::queued) {
            outstanding_.emplace(Outstanding{ticket, op, false});
            emit_submitted(&ticket, op);
        } else {
            outstanding_.reset();
            emit_rejected(&ticket, op, result);
        }
        return result;
    }

    template <class Op> bool launch(Op input, TraceOp op) {
        Ticket const ticket = next_ticket();
        Enqueue const result = dispatch(ticket, transfer::move(input), op);
        if (result == Enqueue::queued)
            return true;
        // Rejected before execution: the boundary is known not applied, so it is
        // terminal evidence rather than an unresolved operation.
        Fault const fault{rejected_kind(result), Extent::not_applied,
                          std::string(op_name(op)) + " rejected at submit"};
        emit_failure(TraceEffect{ticket, op}, fault.kind, fault.extent, round_for(op),
                     fault.diagnostic);
        if (op == TraceOp::close_turn) {
            ExitKind const kind = program_ ? program_->exit : ExitKind::aborted;
            std::string const reason =
                program_ ? program_->exit_reason : std::string{"close_rejected"};
            retain_close(PendingClose{ticket, kind, reason, ClosePoint::not_attempted}, fault.kind);
            release(program_->lease,
                    CloseCode{MemoryStatus::pending, ClosePoint::not_attempted, fault.kind});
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
        if (!program_ || outstanding_)
            return false;
        switch (program_->stage.state()) {
        case Stage::Open:
            if (auto* chat = std::get_if<UserInput>(&program_->opening)) {
                return launch(Open{std::exchange(*chat, {})}, TraceOp::open);
            }
            return launch(OpenBackground{std::get<BackgroundInput>(program_->opening)},
                          TraceOp::open);
        case Stage::Preflight:
            return launch(Preflight{program_->loop_mode.mode()}, TraceOp::preflight);
        case Stage::Interject:
            return launch(Interject{user_prefix(limits_.queued_users)}, TraceOp::interject);
        case Stage::Generate:
            return launch(Generate{program_->loop_mode.mode()}, TraceOp::generate);
        case Stage::Compact:
            return launch(
                Compact{*program_->compaction_budget, program_->compaction_generations >= 3},
                TraceOp::compact);
        case Stage::Accept:
            return launch(Accept{*program_->draft, program_->loop_mode.mode()}, TraceOp::accept);
        case Stage::Invoke:
            if (program_->next_call >= program_->batch->ordered_calls.size() ||
                program_->next_call > program_->tool_sequence) {
                emit_failure(program_->lease, FaultKind::schema, Extent::not_applied,
                             program_->round, "invalid accepted call extent");
                finish_program(ExitKind::aborted, "invalid_accepted_call_extent");
                return true;
            }
            if (program_->tool_sequence == std::numeric_limits<std::uint64_t>::max()) {
                emit_failure(program_->lease, FaultKind::unavailable, Extent::not_applied,
                             program_->round, "tool sequence exhausted");
                finish_program(ExitKind::aborted, "tool_sequence_exhausted");
                return true;
            }
            return launch(Invoke{program_->batch->handle,
                                 program_->batch->ordered_calls[program_->next_call],
                                 {program_->next_call, program_->batch->ordered_calls.size(),
                                  program_->tool_sequence}},
                          TraceOp::invoke);
        case Stage::Seal: {
            std::variant<BatchRef, AnswerRound> const round =
                program_->sealing_answer
                    ? std::variant<BatchRef, AnswerRound>{AnswerRound{}}
                    : std::variant<BatchRef, AnswerRound>{program_->batch->handle};
            return launch(SealRound{round}, TraceOp::seal_round);
        }
        case Stage::PresentUpdate:
            return launch(
                PresentUpdate{std::get<MidTextRef>(std::exchange(program_->batch->mid_text, {}))},
                TraceOp::present_update);
        case Stage::Reply:
            return launch(Reply{*std::exchange(program_->final_text, std::nullopt)},
                          TraceOp::reply);
        case Stage::Close:
            return launch(CloseTurn{program_->exit, program_->exit_reason}, TraceOp::close_turn);
        case Stage::Released:
        case Stage::COUNT:
            std::terminate(); // release resets Program before another pump
        }
        return false;
    }

    void pump() {
        // Bounded: each pass either admits one turn or issues one effect.
        for (int pass = 0; pass < 8; ++pass) {
            if (program_) {
                if (!step())
                    return;
                continue;
            }
            if (closing_.sent() || users_.empty())
                return;
            Admission const reason = current_view().admission(TurnKind::chat);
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
            if (!program_->closing())
                cooperative_stop();
            return;
        }
        if (outstanding_)
            return;
        if (pending_close_ && !close_retry_done_) {
            // Retry only a known pending close: memory cleanup, same original ticket.
            close_retry_done_ = true;
            PendingClose const retained = *pending_close_;
            (void)dispatch(retained.original, CloseTurn{retained.kind, retained.reason},
                           TraceOp::close_turn);
        }
    }

    bool ready_to_join() {
        if (program_ || outstanding_ || owner_active_ || control_hold_ || temporary_hold_)
            return false;
        if (pending_close_ && !close_retry_done_)
            return false;
        // Accepted timer receipts are a resident obligation, not an assumption
        // about a queued arm surviving a lower executor close.
        return timers_.empty();
    }

    static std::string_view control_name(ControlWorkKind kind) {
        switch (kind) {
        case ControlWorkKind::idle_operation:
            return "control:idle_operation";
        case ControlWorkKind::context_change:
            return "control:context_change";
        case ControlWorkKind::memory_maintenance:
            return "memory_maintenance";
        case ControlWorkKind::reset:
            return "quiescing:reset";
        case ControlWorkKind::temporary_turn:
            return "temporary_turn";
        }
        std::terminate();
    }

    void send_control_claim(ControlOffer const* offer, ControlClaimReceipt receipt) {
        if (offer->receive(transfer::move(receipt)) != ReceiptDelivery::delivered) {
            // A lost admission receipt cannot silently strand a hold.
            if (control_hold_ && control_hold_->reference == offer->owner.reference) {
                control_hold_.reset();
                control_uncertain_ = true;
            }
            if (temporary_hold_ && temporary_hold_->reference == offer->owner.reference) {
                temporary_hold_.reset();
                control_uncertain_ = true;
            }
            owner_fault(
                {FaultKind::transport, Extent::uncertain, "control claim receipt receiver failed"});
        }
    }

    void reduce_control_offer(ControlOffer offer) {
        std::optional<ControlUnavailable> refusal;
        if (offer.owner.reference <= last_control_identity_)
            refusal.emplace(ControlUnavailable::stale);
        else
            last_control_identity_ = offer.owner.reference;
        if (!refusal) {
            if (closing_.sent())
                refusal.emplace(ControlUnavailable::closing);
            else if (!serving_ || control_hold_ || !barriers_.empty())
                refusal.emplace(ControlUnavailable::barrier);
            else if (offer.origin_owner_attempt &&
                     (!owner_active_ || owner_active_->attempt != offer.origin_owner_attempt))
                refusal.emplace(ControlUnavailable::stale);
            else if (offer.owner.kind == ControlWorkKind::temporary_turn) {
                if (temporary_hold_)
                    refusal.emplace(ControlUnavailable::owner_busy);
                else if (other_work())
                    refusal.emplace(ControlUnavailable::unresolved_close);
                else {
                    // A borrowed temporary context has a separate exact
                    // slot. It does not reserve or hold the main turn lane.
                    temporary_hold_.emplace(offer.owner);
                    publish_view();
                    send_control_claim(&offer, ControlClaimed{offer.owner});
                    return;
                }
            } else if (temporary_hold_)
                refusal.emplace(ControlUnavailable::owner_busy);
            else if (offer.owner.kind == ControlWorkKind::reset) {
                // Reset owns quiescence before stopping/draining the old
                // turn. The business owner receives no permission to mutate
                // history until that turn has actually joined.
                control_hold_.emplace(offer.owner);
                pending_reset_claim_.emplace(transfer::move(offer));
                if (program_ && !program_->closing())
                    cooperative_stop();
                publish_view();
                return;
            } else if (program_ || outstanding_)
                refusal.emplace(ControlUnavailable::active_turn);
            else if (other_work())
                refusal.emplace(ControlUnavailable::unresolved_close);
            else if (current_view().pending_users)
                refusal.emplace(ControlUnavailable::pending_users);
            else if (has_work_ &&
                     (sources_dirty_ || unscanned_users_possible_ || owner_wake_pending_.sent() ||
                      (owner_active_ &&
                       std::holds_alternative<ScanSources>(owner_active_->operation))) &&
                     !(offer.origin_owner_attempt && owner_active_ &&
                       owner_active_->attempt == offer.origin_owner_attempt &&
                       owner_active_->ordered_control &&
                       (offer.owner.kind == ControlWorkKind::context_change ||
                        offer.owner.kind == ControlWorkKind::idle_operation)))
                refusal.emplace(ControlUnavailable::pending_sources);
            else if (offer.owner.kind != ControlWorkKind::context_change &&
                     (!owner_queue_.empty() ||
                      (owner_active_ && owner_active_->attempt != offer.origin_owner_attempt)))
                refusal.emplace(ControlUnavailable::owner_busy);
        }
        if (refusal) {
            send_control_claim(&offer, ControlRefused{*refusal});
            return;
        }
        control_hold_.emplace(offer.owner);
        // The owner may immediately consult the claim's coherent view.
        publish_view();
        send_control_claim(&offer, ControlClaimed{offer.owner});
    }

    void reduce_control_release(ControlRelease release) {
        bool const temporary = release.owner.kind == ControlWorkKind::temporary_turn;
        auto* held = &(temporary ? temporary_hold_ : control_hold_);
        bool const current = *held && (*held)->reference == release.owner.reference &&
                             (*held)->kind == release.owner.kind &&
                             (temporary || !pending_reset_claim_);
        if (current) {
            if (release.reset_committed) {
                pending_close_.reset();
                fence_.reset();
                close_retry_done_ = false;
            }
            held->reset();
            if (has_work_) {
                sources_dirty_ = true;
                owner_retry_ready();
            }
            publish_view();
        }
        if (release.receive(current
                                ? ControlReleaseDisposition::released
                                : ControlReleaseDisposition::stale) != ReceiptDelivery::delivered)
            owner_fault({FaultKind::transport, Extent::uncertain,
                         "control release receipt receiver failed"});
    }

    void refuse_pending_reset(ControlUnavailable reason) {
        if (!pending_reset_claim_)
            return;
        auto offer = *std::exchange(pending_reset_claim_, std::nullopt);
        control_hold_.reset();
        if (has_work_) {
            sources_dirty_ = true;
            owner_retry_ready();
        }
        publish_view();
        send_control_claim(&offer, ControlRefused{reason});
    }

    void settle_reset_claim() {
        if (!pending_reset_claim_)
            return;
        if (closing_.sent()) {
            refuse_pending_reset(ControlUnavailable::closing);
            return;
        }
        if (program_ || outstanding_ ||
            (owner_active_ && owner_active_->attempt != pending_reset_claim_->origin_owner_attempt))
            return;
        auto offer = *std::exchange(pending_reset_claim_, std::nullopt);
        publish_view();
        send_control_claim(&offer, ControlClaimed{offer.owner});
    }

    // ---- joined native owner-work lane ----
    static bool valid_owner_ref(OwnerEventRef ref) {
        return ref.reference &&
               (ref.kind == OwnerEventKind::user || ref.kind == OwnerEventKind::control ||
                ref.kind == OwnerEventKind::ordinary);
    }

    std::size_t reserve_owner_capacity(std::size_t maximum) {
        return owner_reserved_.acquire_up_to(maximum);
    }

    void release_owner_capacity(std::size_t count) {
        owner_reserved_.release(count);
    }

    void owner_retry_ready() {
        if (!has_work_)
            return;
        ++owner_retry_epoch_;
        owner_user_blocked_ = false;
        owner_port_blocked_ = false;
    }

    void owner_fault(Fault fault) {
        if (fault.extent == Extent::uncertain)
            unresolved_.push_back(fault);
        emit_failure(std::monostate{}, fault.kind, fault.extent, std::nullopt,
                     std::exchange(fault.diagnostic, {}));
    }

    void enqueue_transferred_owner(OwnerEventRef ref, bool user_already_counted) {
        if (!owned_event_refs_.insert(ref.reference).second) {
            // A duplicate ref cannot retire the other transfer's actual
            // business record. Reject it without replaying or discarding it.
            release_owner_capacity(1);
            if (user_already_counted && ref.kind == OwnerEventKind::user)
                owner_users_pending_.release();
            owner_fault({FaultKind::schema, Extent::uncertain, "duplicate owner event reference"});
            return;
        }
        if (!user_already_counted && ref.kind == OwnerEventKind::user) {
            if (!owner_users_pending_.acquire())
                std::terminate();
        }
        if (closing_.sent()) {
            forget_owner_event(ref, true);
            return;
        }
        owner_queue_.emplace_back(ref);
    }

    void forget_owner_event(OwnerEventRef ref, bool discard) {
        if (owned_event_refs_.erase(ref.reference) != 1)
            std::terminate();
        release_owner_capacity(1);
        if (ref.kind == OwnerEventKind::user)
            owner_users_pending_.release();
        if (discard)
            (*ports_->work)->discard_owner_event(ref);
    }

    bool install_owner_batch(OwnerEventBatch const* batch, std::size_t reserved, bool scan) {
        std::set<std::uint64_t> incoming;
        bool valid = batch->events.size() <= reserved;
        for (auto ref : batch->events) {
            if (!valid_owner_ref(ref) || owned_event_refs_.count(ref.reference) ||
                !incoming.insert(ref.reference).second)
                valid = false;
        }
        if (!valid) {
            release_owner_capacity(reserved);
            incoming.clear();
            for (auto ref : batch->events) {
                if (incoming.size() >= reserved)
                    break;
                if (valid_owner_ref(ref) && !owned_event_refs_.count(ref.reference) &&
                    incoming.insert(ref.reference).second)
                    (*ports_->work)->discard_owner_event(ref);
            }
            owner_fault({FaultKind::schema, Extent::uncertain, "invalid owner event batch"});
            return false;
        }
        release_owner_capacity(reserved - batch->events.size());
        for (auto ref : batch->events)
            enqueue_transferred_owner(ref, false);
        if (scan) {
            sources_more_ = batch->more;
            unscanned_users_possible_ = batch->unscanned_users_possible;
        } else {
            sources_more_ = sources_more_ || batch->more;
            unscanned_users_possible_ =
                unscanned_users_possible_ || batch->unscanned_users_possible;
        }
        return true;
    }

    template <class Op> bool issue_owner_work(Op op, std::size_t reserved) {
        if (owner_attempt_ == std::numeric_limits<std::uint64_t>::max()) {
            release_owner_capacity(reserved);
            owner_port_blocked_ = true;
            owner_fault(
                {FaultKind::unavailable, Extent::not_applied, "owner work attempts exhausted"});
            return false;
        }
        auto const attempt = ++owner_attempt_;
        bool ordered_control = false;
        if constexpr (std::is_same_v<Op, DispatchOwnerEvent>) {
            // The scheduler normally finishes discovery before dispatch. If
            // capacity or a producer wake prevents that, keep the source guard
            // strict. A later wake alone cannot revoke an already ordered
            // control action; known users, barriers and active turns are still
            // checked at the actual claim.
            ordered_control = op.event.kind == OwnerEventKind::control && !sources_dirty_ &&
                              !unscanned_users_possible_ && !owner_wake_pending_.sent();
        }
        owner_active_.emplace(
            ActiveOwnerWork{attempt, op, reserved, owner_retry_epoch_, ordered_control});
        // Business prepare/handler may consult the resident's current phase.
        // Publish the settled reduction before making its request readable.
        publish_view();
        auto const accepted =
            (*ports_->work)
                ->submit_owner_work(OwnerRequest<Op>{
                    attempt, op,
                    [route = receipt_route_, attempt](OwnerTerminal<Op> terminal) noexcept {
                        route->send(&State::deliver_owner_work<Op>, attempt,
                                    transfer::move(terminal));
                    }});
        if (accepted == Enqueue::queued)
            return true;
        owner_active_.reset();
        release_owner_capacity(reserved);
        owner_port_blocked_ = true; // retry only on a later producer/capacity wake
        owner_fault({rejected_kind(accepted), Extent::not_applied, "owner work submit rejected"});
        return false;
    }

    template <class Op>
    static QueuedTask deliver_owner_work(std::uint64_t attempt, OwnerTerminal<Op> terminal) {
        return ingress_task(
            pending(transfer::move(terminal), [attempt](OwnerTerminal<Op> value) noexcept {
                if (!active_owner_)
                    std::terminate();
                active_owner_->settle_owner_work<Op>(attempt, transfer::move(value));
                active_owner_->after_item();
            }));
    }

    template <class Op> void settle_owner_work(std::uint64_t attempt, OwnerTerminal<Op> terminal) {
        if (!owner_active_ || owner_active_->attempt != attempt ||
            !std::holds_alternative<Op>(owner_active_->operation))
            return; // stale terminal cannot settle a successor
        auto work = *std::exchange(owner_active_, std::nullopt);
        auto const op = std::get<Op>(work.operation);
        if (std::holds_alternative<Fault>(terminal)) {
            release_owner_capacity(work.reserved);
            if constexpr (std::is_same_v<Op, ScanSources>) {
                sources_more_ = false;
                unscanned_users_possible_ = false;
            } else if constexpr (std::is_same_v<Op, DispatchOwnerEvent>) {
                forget_owner_event(op.event, true); // may already have been consumed by owner
            } else
                (*ports_->work)->discard_timer_callback(op.reference);
            owner_fault(std::get<Fault>(transfer::move(terminal)));
            return;
        }
        auto result = std::get<typename Op::Result>(transfer::move(terminal));
        if constexpr (std::is_same_v<Op, ScanSources>) {
            if (!install_owner_batch(&result, work.reserved, true)) {
                sources_more_ = false;
                unscanned_users_possible_ = false;
            }
        } else if constexpr (std::is_same_v<Op, DispatchOwnerEvent>) {
            if (result.disposition == OwnerDispatchDisposition::retry) {
                if (op.event.kind != OwnerEventKind::user || !result.derived.events.empty()) {
                    (void)install_owner_batch(&result.derived, work.reserved, false);
                    forget_owner_event(op.event, true);
                    owner_fault(
                        {FaultKind::schema, Extent::uncertain, "invalid owner event retry"});
                    return;
                }
                (void)install_owner_batch(&result.derived, work.reserved, false);
                if (closing_.sent())
                    forget_owner_event(op.event, true);
                else {
                    owner_queue_.emplace_front(op.event);
                    owner_user_blocked_ = work.retry_epoch == owner_retry_epoch_;
                }
            } else {
                (void)install_owner_batch(&result.derived, work.reserved, false);
                forget_owner_event(op.event, false);
            }
        } else
            (void)result;
    }

    void retire_due_callback(std::uint64_t id) {
        auto record = timers_.find(id);
        if (record == timers_.end())
            std::terminate();
        record->second.advance<TimerEvent::DiscardCallback>();
        timers_.erase(record);
        (*ports_->work)->discard_timer_callback(id);
    }

    void pump_owner_work() {
        if (!has_work_ || !serving_ || owner_active_ || owner_port_blocked_ || closing_.sent() ||
            (control_hold_ && control_hold_->kind == ControlWorkKind::reset))
            return;
        // A blocked raw user retains its exact ref but cannot prevent a
        // control event or deadline behind it from executing.
        auto eligible = [this](OwnerQueueItem item) {
            auto* ref = std::get_if<OwnerEventRef>(&item);
            return !ref || ref->kind != OwnerEventKind::user || !owner_user_blocked_;
        };
        auto find_next = [this, eligible] {
            return std::find_if(owner_queue_.begin(), owner_queue_.end(), eligible);
        };
        // Complete source discovery before dispatch when capacity permits.
        // `more` alone is only a rescan hint, not potential user work.
        bool const scan = sources_dirty_ || unscanned_users_possible_ ||
                          (sources_more_ && find_next() == owner_queue_.end());
        if (scan) {
            if (auto room = reserve_owner_capacity(limits_.queued_events)) {
                sources_dirty_ = false;
                sources_more_ = false;
                if (!issue_owner_work(ScanSources{room}, room))
                    sources_dirty_ = true;
                return;
            }
        }
        // A cancellation may have won after the deadline receipt but before
        // callback transfer. Retire without invoking business code.
        for (;;) {
            auto next = find_next();
            if (next == owner_queue_.end())
                return;
            if (auto* ref = std::get_if<OwnerEventRef>(&*next)) {
                auto event = *ref;
                auto room = reserve_owner_capacity(limits_.queued_events);
                if (issue_owner_work(DispatchOwnerEvent{event, room}, room))
                    owner_queue_.erase(next);
                return;
            }
            auto id = std::get<DueTimer>(*next).identity;
            auto it = timers_.find(id);
            if (it == timers_.end())
                std::terminate();
            if (it->second.cancelled) {
                owner_queue_.erase(next);
                retire_due_callback(id);
                continue;
            }
            // Release the deadline slot atomically with callback transfer;
            // its owner may schedule a replacement from inside the callback.
            if (issue_owner_work(RunTimerCallback{id}, 0)) {
                it->second.advance<TimerEvent::TransferCallback>();
                timers_.erase(it);
                owner_queue_.erase(next);
            }
            return;
        }
    }

    void shutdown_owner_work() {
        if (!has_work_)
            return;
        while (!owner_queue_.empty()) {
            auto item = owner_queue_.front();
            owner_queue_.pop_front();
            if (auto* ref = std::get_if<OwnerEventRef>(&item))
                forget_owner_event(*ref, true);
            else
                retire_due_callback(std::get<DueTimer>(item).identity);
        }
        unscanned_users_possible_ = false;
        sources_more_ = false;
        sources_dirty_ = false;
    }

    // ---- deadline ownership, only on the resident owner loop ----
    void finish_timer(std::uint64_t id, TimerDisposition disposition) {
        auto it = timers_.find(id);
        if (it == timers_.end())
            std::terminate();
        if (it->second.cancelled)
            disposition = TimerDisposition::cancelled;
        else if (disposition == TimerDisposition::due && closing_.sent())
            disposition = TimerDisposition::shutdown;
        auto receive = std::exchange(it->second.offer.receive, {});
        if (disposition == TimerDisposition::due && has_work_)
            it->second.advance<TimerEvent::ReportDue>();
        else {
            it->second.advance<TimerEvent::ReportTerminal>();
            timers_.erase(it);
        } // native owner callbacks retain the identity until transfer
        if (receive(TimerReceipt{id, disposition}) != ReceiptDelivery::delivered) {
            unresolved_.push_back(
                {FaultKind::transport, Extent::uncertain, "timer receipt receiver failed"});
            if (disposition == TimerDisposition::due && has_work_) {
                retire_due_callback(id);
                return;
            }
        }
        if (disposition == TimerDisposition::due && has_work_)
            owner_queue_.emplace_back(DueTimer{id});
    }

    void arm_timer(std::uint64_t id) {
        // Shutdown can settle a transferred record before this queued arm
        // reduces. Its non-reusable accepted ID is then inert.
        auto it = timers_.find(id);
        if (it == timers_.end())
            return;
        if (it->second.phase.state() != TimerState::Transferred)
            std::terminate();
        if (closing_.sent() || timer_shutdown_) {
            finish_timer(id, TimerDisposition::shutdown);
            return;
        }
        if (it->second.cancelled) {
            finish_timer(id, TimerDisposition::cancelled);
            return;
        }
        if (!deadlines_.emplace(it->second.expires, id).second)
            std::terminate();
        it->second.advance<TimerEvent::Arm>();
        rearm_timer();
    }

    void prune_cancelled_timers() {
        for (auto it = deadlines_.begin(); it != deadlines_.end();) {
            auto id = it->second;
            auto record = timers_.find(id);
            if (record == timers_.end())
                std::terminate();
            if (!record->second.cancelled) {
                ++it;
                continue;
            }
            deadlines_.erase(it++);
            finish_timer(id, TimerDisposition::cancelled);
        }
        rearm_timer();
    }

    void expire_timers() {
        auto const now = uv_hrtime();
        while (!deadlines_.empty() && deadlines_.begin()->first <= now) {
            auto id = deadlines_.begin()->second;
            deadlines_.erase(deadlines_.begin());
            finish_timer(id, TimerDisposition::due);
        }
        rearm_timer();
    }

    void rearm_timer() {
        if (!timer_initialized_ || timer_shutdown_ || timer_due_tick_)
            return;
        if (deadlines_.empty()) {
            (void)uv_timer_stop(&deadline_timer_);
            armed_deadline_.reset();
            return;
        }
        auto const next = deadlines_.begin()->first;
        if (armed_deadline_ == next)
            return;
        auto const now = uv_hrtime();
        auto const delta = next > now ? next - now : 0;
        auto const delay =
            delta / kNanosecondsPerMillisecond + (delta % kNanosecondsPerMillisecond != 0);
        // libuv caches its loop clock. Round up, never fire before the
        // requested monotonic deadline, and check the deadline again on wake.
        uv_update_time(&loop_);
        auto const error = uv_timer_start(
            &deadline_timer_,
            [](uv_timer_t* handle) noexcept {
                auto* self = &*static_cast<State*>(handle->data);
                self->armed_deadline_.reset();
                if (self->timer_due_tick_ || self->closing_.sent())
                    return;
                self->timer_due_tick_ = true;
                flux_foundry::task_wrapper_sbo task{[state = self]() noexcept {
                    state->timer_due_tick_ = false;
                    state->expire_timers();
                    state->after_item();
                }};
                if (!self->executor_->enqueue(transfer::move(task)))
                    std::terminate();
            },
            delay, 0);
        if (error == 0) {
            armed_deadline_.emplace(next);
            return;
        }
        // Failed arming cannot silently strand transferred callbacks.
        (void)uv_timer_stop(&deadline_timer_);
        armed_deadline_.reset();
        unresolved_.push_back(
            {FaultKind::unavailable, Extent::not_applied, "cannot arm resident deadline"});
        while (!deadlines_.empty()) {
            auto id = deadlines_.begin()->second;
            deadlines_.erase(deadlines_.begin());
            finish_timer(id, TimerDisposition::unavailable);
        }
    }

    void shutdown_timers() {
        if (timer_shutdown_)
            return;
        timer_shutdown_ = true;
        if (timer_initialized_) {
            (void)uv_timer_stop(&deadline_timer_);
            uv_close(interop::uv_handle(&deadline_timer_), nullptr);
        }
        while (!deadlines_.empty()) {
            auto id = deadlines_.begin()->second;
            deadlines_.erase(deadlines_.begin());
            finish_timer(id, TimerDisposition::shutdown);
        }
        // The owner registry, not a queued arm, owns the receipt. Closing
        // fences further owner admission. Settle unarmed records now, then
        // late arm commands observe Settled and are inert. Due callbacks have
        // already reported their timer receipt and are retired separately.
        for (;;) {
            auto found = timers_.begin();
            while (found != timers_.end() && found->second.phase.state() != TimerState::Transferred)
                ++found;
            if (found == timers_.end())
                break;
            finish_timer(found->first, TimerDisposition::shutdown);
        }
    }

    Drain drain() const {
        Drain result{false, unresolved_, fence_};
        if (pending_close_) {
            result.unresolved.push_back(
                Fault{FaultKind::closure_pending, Extent::not_applied,
                      "known pending close retained: " + pending_close_->reason});
        }
        result.clean = result.unresolved.empty() && !fence_;
        return result;
    }

    template <class Op>
    static QueuedTask deliver(Ticket ticket, TraceOp op, Terminal<Op> terminal) {
        Completion done{transfer::move(ticket), op, std::nullopt, std::monostate{}};
        if constexpr (std::is_same_v<Op, CloseTurn>) {
            done.value.emplace<CloseReceipt>(transfer::move(terminal));
        } else if (std::holds_alternative<Fault>(terminal)) {
            done.fault.emplace(std::get<Fault>(transfer::move(terminal)));
        } else {
            done.value.emplace<typename Op::Result>(
                std::get<typename Op::Result>(transfer::move(terminal)));
        }
        return ingress_task(pending(transfer::move(done), [](Completion value) noexcept {
            if (!active_owner_)
                std::terminate();
            active_owner_->ingest_completion(transfer::move(value));
        }));
    }

    // ---- owner-loop entry points ----
    void ingest(Event event) {
        bool const is_user = std::holds_alternative<UserInput>(event);
        (void)events_in_flight_.release();
        owner_retry_ready();
        // Ingress is quiesced at stop; a receipt still has to settle.
        if (!closing_.sent()) {
            reduce_event(transfer::move(event));
        } else if (auto* background = std::get_if<BackgroundOffer>(&event)) {
            // Queued means the offer was transferred, even if shutdown wins
            // before reduction. Return it explicitly instead of dropping it.
            notify_background(&background->receive,
                              BackgroundRefused{BackgroundUnavailable::closing});
        } else if (auto* control = std::get_if<ControlOffer>(&event)) {
            send_control_claim(&*control, ControlRefused{ControlUnavailable::closing});
        } else if (is_user) {
            release_user_identity(&(std::get<UserInput>(event).message_id));
            pending_users_ -= 1;
        }
        after_item();
    }

    void ingest_completion(Completion done) {
        reduce_completion(transfer::move(done));
        after_item();
    }

    void after_item() {
        // A stop arriving during this reduction has its own FF tick. Only a
        // reduction that drained owner timers/work may close the executor.
        const bool stopping = closing_.sent();
        if (stopping) {
            shutdown_timers();
            shutdown_owner_work();
            if (pending_reset_claim_)
                refuse_pending_reset(ControlUnavailable::closing);
            if (control_hold_ && control_owner_abandoned_.sent()) {
                control_hold_.reset();
                owner_fault({FaultKind::transport, Extent::uncertain,
                             "control owner abandoned its exclusive hold"});
            }
            if (temporary_hold_ && control_owner_abandoned_.sent()) {
                temporary_hold_.reset();
                owner_fault({FaultKind::transport, Extent::uncertain,
                             "control owner abandoned its temporary turn"});
            }
            drive_shutdown();
        }
        pump();
        // A close submission can be refused by a vanished owner while
        // shutdown is already driving this item. That creates a known
        // pending-close obligation after the first shutdown pass. Consume
        // its bounded retry now; there may be no future ingress tick.
        if (closing_.sent())
            drive_shutdown();
        settle_reset_claim();
        pump_owner_work();
        publish_view();
        if (stopping && ready_to_join()) {
            // Idempotent: the close gate rejects a second request. Closing on the loop
            // thread releases the async handle once the accepted tasks drained.
            if (ports_->service && !service_shutdown_) {
                service_shutdown_ = true;
                (*ports_->service)->shutdown();
            }
            // No outstanding receipt remains. Fence the callback ingress
            // before FF stops accepting; in-flight stale receipts queue and join.
            receipt_route_->close();
            if (executor_)
                executor_->close();
        }
    }

    HumanLoopIngress human_loop_ingress() {
        return {[this](UserInput input) {
                    if (active_owner_ != this)
                        return Enqueue::closed;
                    if (input.body || input.binding.empty() ||
                        bool(input.text) == bool(input.human_body))
                        return Enqueue::invalid;
                    return post(Event(transfer::move(input)));
                },
                [this]() {
                    auto current = active_owner_ == this ? active_owner() : std::optional<Lease>{};
                    if (current && current->kind != TurnKind::chat)
                        current.reset();
                    return current;
                },
                [this](Lease owner) {
                    if (active_owner_ != this)
                        return Enqueue::closed;
                    if (owner.kind != TurnKind::chat)
                        return Enqueue::invalid;
                    return post(Event(Interrupt{transfer::move(owner)}));
                },
                [this]() {
                    if (active_owner_ != this)
                        return View{};
                    auto result = view();
                    // The owner can observe a stop latch before its queued
                    // publication tick; do not start new held work in that gap.
                    result.quiescing = closing_.sent();
                    return result;
                },
                [this]() {
                    if (active_owner_ != this || !closing_.try_notify())
                        return;
                    // The owner cannot wait on its own queue. A full queue already
                    // contains work whose after_item observes the close latch.
                    flux_foundry::task_wrapper_sbo tick{[this]() noexcept { after_item(); }};
                    if (executor_)
                        (void)executor_->enqueue(transfer::move(tick));
                },
                [this](ReceiptSink<ControlClaimReceipt> done) {
                    if (active_owner_ != this || !done ||
                        last_control_identity_ == std::numeric_limits<std::uint64_t>::max())
                        return Enqueue::closed;
                    return post(Event(ControlOffer{
                        {last_control_identity_ + 1, ControlWorkKind::memory_maintenance},
                        0,
                        transfer::move(done)}));
                },
                [this](ControlLease owner, ReceiptSink<ControlReleaseDisposition> done) {
                    if (active_owner_ != this || owner.kind != ControlWorkKind::memory_maintenance)
                        return Enqueue::invalid;
                    return release_control({owner, transfer::move(done)});
                },
                [this](std::uint64_t delay, ReceiptSink<TimerReceipt> done) {
                    if (active_owner_ != this || !done ||
                        last_timer_id_ == std::numeric_limits<std::uint64_t>::max())
                        return CacheTimerAdmission{Enqueue::closed};
                    const auto identity = last_timer_id_ + 1;
                    auto result = schedule_timer({identity, delay, transfer::move(done)});
                    return CacheTimerAdmission{result, result == Enqueue::queued ? identity : 0};
                },
                [this](std::uint64_t identity) {
                    return active_owner_ == this && cancel_timer_owner(identity);
                }};
    }

    void run() {
        if (auto status = uv_loop_init(&loop_); status != 0) {
            startup_failure_.emplace(ResidentCreateFailure{ResidentCreateCode::loop_init, status});
            unresolved_.push_back(
                {FaultKind::unavailable, Extent::not_applied, "cannot initialize resident loop"});
            mark_stopped();
            return;
        }
        // Receipts must never wait behind a full event queue: the ring carries the event
        // quota plus one slot per outstanding effect, separately bounded timer
        // arms and coalesced cancel/due commands, plus one drain budget.
        std::size_t const capacity =
            5 * limits_.queued_events + limits_.outstanding_effects + kDrainBudget + 8;
        executor_.emplace(&loop_, capacity, kDrainBudget);
        if (!executor_ || executor_->error() != 0) {
            startup_failure_.emplace(ResidentCreateFailure{ResidentCreateCode::executor_init,
                                                           executor_ ? executor_->error() : 0});
            executor_.reset();
            close_loop();
            unresolved_.push_back({FaultKind::unavailable, Extent::not_applied,
                                   "cannot initialize resident executor"});
            mark_stopped();
            return;
        }
        if (auto status = uv_timer_init(&loop_, &deadline_timer_); status != 0) {
            startup_failure_.emplace(ResidentCreateFailure{ResidentCreateCode::timer_init, status});
            unresolved_.push_back({FaultKind::unavailable, Extent::not_applied,
                                   "cannot initialize resident deadline timer"});
            executor_->close();
            uv_run(&loop_, UV_RUN_DEFAULT);
            close_loop();
            mark_stopped();
            return;
        }
        receipt_route_->bind(lease::access::make_ro<lease::access::shared>(executor_->sender));
        uv_handle_set_data(interop::uv_handle(&deadline_timer_), this);
        timer_initialized_ = true;
        if (ports_->service &&
            !(*ports_->service)
                 ->attach(&loop_, human_loop_ingress(), [this](BackgroundOffer offer) {
                     if (active_owner_ != this)
                         return Enqueue::closed;
                     return post(Event(transfer::move(offer)));
                 })) {
            startup_failure_.emplace(ResidentCreateFailure{ResidentCreateCode::service_attach});
            unresolved_.push_back({FaultKind::unavailable, Extent::not_applied,
                                   "cannot initialize resident I/O service"});
            service_shutdown_ = true;
            (*ports_->service)->shutdown();
            shutdown_timers();
            executor_->close();
            uv_run(&loop_, UV_RUN_DEFAULT);
            close_loop();
            mark_stopped();
            return;
        }
        publish_view();
        executor_ready_.notify();
        startup_.count_down();
        uv_run(&loop_, UV_RUN_DEFAULT);
        close_loop();
        mark_stopped();
    }

    void close_loop() {
        if (auto status = uv_loop_close(&loop_); status != 0)
            unresolved_.push_back(
                {FaultKind::transport, Extent::uncertain,
                 std::string("cannot close resident loop: ") + uv_strerror(status)});
    }

    void mark_stopped() {
        receipt_route_->close();
        {
            if (!timers_.empty())
                unresolved_.push_back({FaultKind::transport, Extent::uncertain,
                                       "unsettled deadline registry at owner join"});
        }
        final_drain_.emplace(drain());
        loop_done_.notify();
        ports_->observer->stopped();
        if (!executor_ready_.sent())
            startup_.count_down();
    }
};

Resident::Resident(CreationKey, std::unique_ptr<State> state) noexcept
    : state_(transfer::move(state)) {}
Resident::Creation Resident::create(Limits limits, ResidentPorts ports) noexcept {
    return create(limits, transfer::move(ports), {});
}
Resident::Creation Resident::create(Limits limits, ResidentPorts ports,
                                    ForegroundPin foreground) noexcept {
    if (!State::valid_limits(limits))
        return ResidentCreateFailure{ResidentCreateCode::invalid_limits};
    auto state = storage::try_owner<State>(limits, transfer::move(ports));
    if (!state || !state->reply_capacity_ready())
        return ResidentCreateFailure{ResidentCreateCode::allocation};
    auto resident = storage::try_owner<Resident>(CreationKey{}, transfer::move(state));
    if (!resident)
        return ResidentCreateFailure{ResidentCreateCode::allocation};
    auto code = resident->state_->start(transfer::move(foreground));
    if (code)
        return ResidentCreateFailure{ResidentCreateCode::worker_start, code};
    if (auto refused = resident->state_->startup_failure())
        return *refused;
    return resident;
}
#if defined(__cpp_exceptions)
// Compatibility only; never linked into the exception-disabled live kernel.
Resident::Resident(Limits limits, ResidentPorts ports) {
    auto created = create(limits, transfer::move(ports));
    if (auto* failure = std::get_if<ResidentCreateFailure>(&created)) {
        if (failure->code == ResidentCreateCode::invalid_limits)
            throw std::invalid_argument("resident limits must be positive and finite");
        throw std::runtime_error("resident initialization failed");
    }
    state_.reset(std::get<std::unique_ptr<Resident>>(created)->state_.release());
}
#endif
Resident::~Resident() = default;

Enqueue Resident::post_registered_user(std::string id, std::uint64_t reference) {
    return state_->post_registered_user(transfer::move(id), reference);
}
Enqueue Resident::post_registered_body(history::RegisteredBody body, std::uint64_t reference) {
    return state_->post_registered_body(transfer::move(body), reference);
}
Enqueue Resident::post(Event event) {
    return state_->post(transfer::move(event));
}
AdmissionSubmission Resident::post_user_async(UserInput input,
                                              ReceiptSink<UserAdmissionReceipt> receive) {
    return state_->post_user_async(transfer::move(input), transfer::move(receive));
}

bool Resident::notify_sources() {
    return state_->notify_sources();
}

Enqueue Resident::post_owner_event(OwnerEventRef ref) {
    return state_->post_owner_event(ref);
}

Enqueue Resident::release_control(ControlRelease release) {
    return state_->release_control(transfer::move(release));
}

bool Resident::withdraw_control_claim(std::uint64_t reference) {
    return state_->withdraw_control_claim(reference);
}

void Resident::abandon_control_owner() {
    state_->abandon_control_owner();
}

Enqueue Resident::schedule_timer(TimerOffer offer) {
    return state_->schedule_timer(transfer::move(offer));
}

bool Resident::cancel_timer(std::uint64_t identity) {
    return state_->cancel_timer(identity);
}
AdmissionSubmission Resident::schedule_timer_async(TimerOffer offer,
                                                   ReceiptSink<TimerAdmissionReceipt> receive) {
    return state_->schedule_timer_async(transfer::move(offer), transfer::move(receive));
}
AdmissionSubmission Resident::cancel_timer_async(std::uint64_t identity,
                                                 ReceiptSink<TimerCancellationReceipt> receive) {
    return state_->cancel_timer_async(identity, transfer::move(receive));
}

std::uint64_t Resident::admission_revision() const noexcept {
    return state_->admission_revision();
}
ControlFacts Resident::control_facts() const noexcept {
    return state_->control_facts();
}
std::optional<Lease> Resident::active_owner() const {
    return state_->active_owner();
}
std::optional<ControlLease> Resident::control_hold() const noexcept {
    return state_->control_hold();
}
View Resident::snapshot() const {
    return state_->view();
}

void Resident::request_stop() {
    state_->request_stop();
}

Drain Resident::stop_and_join() {
    return state_->join();
}

} // namespace pal::native_v1
