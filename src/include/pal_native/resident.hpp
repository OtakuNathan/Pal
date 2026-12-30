#pragma once
#include "resident_trace.hpp"

#include "effects.hpp"
#include "transfer.hpp"
#include "owner_work.hpp"
#include "control_work.hpp"
#include <memory>
#include <set>

struct uv_loop_s;

namespace pal::native_v1 {

struct Idle {};
struct Running {
    Lease owner;
};
struct Finalizing {
    Lease owner;
};
using Phase = std::variant<Idle, Running, Finalizing>;
enum class ControlActivity { idle, queued, side_turn, running, finalizing, maintenance, quiescing };
enum class ControlBusy { none, main_turn, side_turn, queued, maintenance };
struct ControlFacts {
    std::size_t active_turns{}, queued_inputs{};
    bool quiescing{}, memory_maintenance{}, compaction_active{}, background_eligible{true},
        effects_drained{true};
    ControlActivity activity{ControlActivity::idle};
    ControlBusy busy{ControlBusy::none};
};
struct View {
    [[nodiscard]] Admission admission(TurnKind) const;
    Phase phase;
    std::set<std::string> barriers;
    std::size_t pending_users = 0;
    bool other_work = false;
    std::size_t pending_owner_events = 0;
    bool owner_work_active = false;
    bool source_scan_pending = false;
    std::optional<ControlLease> control_hold = std::nullopt;
    std::optional<ControlLease> temporary_hold = std::nullopt;
    std::uint64_t admission_revision = 0;
    bool serving = true;
    bool compaction_active = false;
    bool quiescing = false;
};

struct Interrupt {
    Lease owner;
};
struct Barrier {
    std::string name;
    bool enabled;
}; // distinct owners' named holds
// Startup can arm deadlines and retain ingress without running business
// handlers before the real module graph and history restore are ready.
struct SetServing {
    bool enabled;
};
struct TaskFinished {
    Lease owner;
}; // native task receipt; not a force-release command

// FF transport acceptance is not the owner-local user admission decision.
// On a submitted command the exact receipt is delivered once. A transport
// refusal creates no owner receipt or pending user identity.
enum class AdmissionSubmission { queued, full, closed, invalid };
struct UserAdmissionReceipt {
    Enqueue outcome;
};
struct TimerAdmissionReceipt {
    Enqueue outcome;
};
struct TimerCancellationReceipt {
    bool accepted;
};

// One-shot native deadline ownership. Identities are positive, strictly
// increasing within a resident session. A queued offer reserves one receipt
// even if cancellation or shutdown wins before it is armed. No receipt occurs
// on a refused offer. Due is permission to dispatch a callback, not evidence
// that the business callback started; an owner may still withdraw its exact
// scope before starting that callback. Receivers only enqueue notifications.
enum class TimerDisposition { due, cancelled, shutdown, unavailable };
struct TimerReceipt {
    std::uint64_t identity;
    TimerDisposition disposition;
};
struct TimerOffer {
    std::uint64_t identity;
    std::uint64_t delay_ms;
    ReceiptSink<TimerReceipt> receive;
};

// A background source offers a prepared observation without creating L1 or
// starting its task. Queued admission is NOT a reservation. Every accepted
// offer gets one decision on the resident loop, even during shutdown. A
// reserved offer additionally gets a joined-task completion, with the actual
// close disposition (absent if startup never opened L1). The source retains
// its input record and module-generation ownership until refusal or completion.
// Receivers must only enqueue owner-local notifications, never wait or drive
// the resident reentrantly; they must be nonthrowing.
enum class BackgroundUnavailable { closing, generation_exhausted, transition_rejected };
struct BackgroundAdmitted {
    Lease owner;
};
struct BackgroundRefused {
    std::variant<Admission, BackgroundUnavailable> reason;
};
struct BackgroundEnded {
    Lease owner;
    ExitKind exit;
    std::optional<CloseCode> close;
};
using BackgroundReceipt = std::variant<BackgroundAdmitted, BackgroundRefused, BackgroundEnded>;
struct BackgroundOffer {
    BackgroundInput input;
    ReceiptSink<BackgroundReceipt> receive;
};
using Event = std::variant<UserInput, Interrupt, Barrier, TaskFinished, BackgroundOffer,
                           ControlOffer, SetServing>;

// In-order bounded-cost observer on the resident loop, borrowed through join;
// no wait or reentrant drive. Evidence is out of band; not L1 or a provider prefix.
class Observer {
    template <class, class> friend class ResidentSlot;
    struct Operations {
        void (*observe)(Observer* self, Trace trace) noexcept;
        void (*view_changed)(Observer* self) noexcept;
        void (*stopped)(Observer* self) noexcept;
    };
    Operations const* const ops_;
    explicit Observer(Operations const* ops) noexcept : ops_(ops) {}
    template <class Slot> static constexpr Operations bind() noexcept {
        return {
            [](Observer* self, Trace trace) noexcept -> void {
                static_assert(noexcept(Slot::get(self)->observe(transfer::move(trace))));
                return Slot::get(self)->observe(transfer::move(trace));
            },
            [](Observer* self) noexcept -> void {
                if constexpr (requires { Slot::get(self)->view_changed(); }) {
                    static_assert(noexcept(Slot::get(self)->view_changed()));
                    return Slot::get(self)->view_changed();
                }
            },
            [](Observer* self) noexcept -> void {
                if constexpr (requires { Slot::get(self)->stopped(); }) {
                    static_assert(noexcept(Slot::get(self)->stopped()));
                    return Slot::get(self)->stopped();
                }
            },

        };
    }

  protected:
    ~Observer() = default;

  public:
    Observer(Observer const&) = delete;
    Observer& operator=(Observer const&) = delete;
    [[nodiscard]] lease::access::exclusive_access<Observer> bind_observer() {
        return lease::access::make_rw(*this);
    }
    void observe(Trace trace) noexcept {
        return ops_->observe(this, transfer::move(trace));
    }
    // A new coherent snapshot has been published. An asynchronous owner may
    // coalesce this notification without polling the reducer.
    void view_changed() noexcept {
        return ops_->view_changed(this);
    }
    // Owner-loop exit notification. No effects remain in flight; a separate
    // caller may join the worker without blocking on a business-owner await.
    void stopped() noexcept {
        return ops_->stopped(this);
    }
};
struct Drain {
    bool clean;
    std::vector<Fault> unresolved;
    std::optional<UnconfirmedCloseResidue> terminal_close;
};

// One FF bounded libuv event/effect/completion loop; Jacquard drives the actual
// synchronous phase transitions (not a model running alongside another scheduler).
// Reserve before task/L1 creation. Startup rollback affects only its own lease.
// Queued users have priority over each background offer; a refused offer is
// returned to its source, not kept in a second hidden resident queue. An
// interjection is folded as one ordered prefix
// only at a running chat's production safe point, never during open tool protocol,
// first preflight or a held compaction ticket. Acknowledge committed prefix only;
// keep opening binding, redo preflight after append. Barriers do not change phase.
//
// Generate leaves a staged draft. The loop orders interrupt against authorizing
// Accept: if interrupt wins abandon draft; if Accept is in flight serialize the
// decision against its publication receipt. Only confirmed post-hook canonical
// assistant+batch publication confers tool authority. No partial/streamed batch.
// A present Batch::mid_text requires PresentUpdate before the first call. Trace
// its ticket as present_update (ordinary effect completion on success); never
// emit local_reply_accepted for it or interpret a presentation fault as an
// outbox rejection. A normal stop does not discard an already accepted batch.
// Repeated normal stop after acceptance latches, never cancels tools: issue each
// authorized call once, sequentially, commit real results and context, seal round,
// then interrupt-close without another model request. Otherwise continue preflight.
// On a final answer seal the round, queue reply, then close L1. Local queue receipt
// is not remote delivery. Failed/uncertain work stays diagnosable, never replayed.
//
// Program finish/cancel -> finalizing; repeated finish/cancel stays finalizing.
// Only the matching joined task receipt there releases the reservation.
// For each CloseReceipt emit point_saved/point_degraded only for that observed
// status, and report not_attempted/unconfirmed explicitly in the ticket's trace.
// Independently retain ClosePending as draining work (cleanup_pending) even
// after task join. CloseUnconfirmed is terminal for this Resident: other_work
// remains true even after matching teardown; no successor can be admitted.
// Never resubmit CloseTurn, query for settlement, or clear this fence from a
// late receipt. Join without waiting for confirmation: return clean=false and
// terminal_close with original ticket, reason and observed point on every drain.
// Only session destruction ends the fence; fresh startup uses normal restore,
// never replay of this ticket. A degraded save alone does not reopen closed RAM.
// Trace both stages under the original ticket so neither failure masks the other.
// Optional native I/O owner on the SAME resident loop. Borrowed through
// stop_and_join. attach() and shutdown() run only on the FF owner. A failed
// attach must still drain any initialized uv handles after shutdown().
// A human channel can enter only normalized semantic bodies and explicit interruption
// through this owner-loop capability. It is not a general Event or tool
// dispatch port. Each closure is valid only until the service joins.
struct CacheTimerAdmission {
    Enqueue outcome;
    std::uint64_t identity = 0;
};
struct HumanLoopIngress {
    std::function<Enqueue(UserInput)> offer;
    std::function<std::optional<Lease>()> current;
    std::function<Enqueue(Lease)> interrupt;
    std::function<View()> view;
    std::function<void()> stop;
    // Narrow loop-owner capability for the actual memory maintenance job.
    std::function<Enqueue(ReceiptSink<ControlClaimReceipt>)> claim_memory;
    std::function<Enqueue(ControlLease, ReceiptSink<ControlReleaseDisposition>)> release_memory;
    // Scoped local deadline offers; the resident allocates the identity.
    std::function<CacheTimerAdmission(std::uint64_t, ReceiptSink<TimerReceipt>)> cache_timer;
    std::function<bool(std::uint64_t)> cancel_cache_timer;
};
// This capability belongs to the loop service, never to a human envelope.
using BackgroundIngress = std::function<Enqueue(BackgroundOffer)>;
class LoopService {
    template <class, class> friend class ResidentSlot;
    struct Operations {
        bool (*attach)(LoopService* self, uv_loop_s* loop, HumanLoopIngress human,
                       BackgroundIngress background) noexcept;
        void (*shutdown)(LoopService* self) noexcept;
    };
    Operations const* const ops_;
    explicit LoopService(Operations const* ops) noexcept : ops_(ops) {}
    template <class Slot> static constexpr Operations bind() noexcept {
        return {
            [](LoopService* self, uv_loop_s* loop, HumanLoopIngress human,
               BackgroundIngress background) noexcept -> bool {
                if constexpr (requires {
                                  Slot::get(self)->attach(loop, transfer::move(human),
                                                          transfer::move(background));
                              }) {
                    static_assert(noexcept(Slot::get(self)->attach(loop, transfer::move(human),
                                                                   transfer::move(background))));
                    return Slot::get(self)->attach(loop, transfer::move(human),
                                                   transfer::move(background));
                } else if constexpr (requires {
                                         Slot::get(self)->attach(loop, transfer::move(human));
                                     }) {
                    static_assert(noexcept(Slot::get(self)->attach(loop, transfer::move(human))));
                    return Slot::get(self)->attach(loop, transfer::move(human));
                } else {
                    static_assert(noexcept(Slot::get(self)->attach(loop)));
                    return Slot::get(self)->attach(loop);
                }
            },
            [](LoopService* self) noexcept -> void {
                static_assert(noexcept(Slot::get(self)->shutdown()));
                return Slot::get(self)->shutdown();
            },

        };
    }

  protected:
    ~LoopService() = default;

  public:
    LoopService(LoopService const&) = delete;
    LoopService& operator=(LoopService const&) = delete;
    [[nodiscard]] lease::access::exclusive_access<LoopService> bind_service() {
        return lease::access::make_rw(*this);
    }
    bool attach(uv_loop_s* loop, HumanLoopIngress human, BackgroundIngress background) noexcept {
        return ops_->attach(this, loop, transfer::move(human), transfer::move(background));
    }
    void shutdown() noexcept {
        return ops_->shutdown(this);
    }
};

enum class ResidentCreateCode {
    invalid_limits,
    allocation,
    worker_start,
    loop_init,
    executor_init,
    timer_init,
    service_attach
};
struct ResidentCreateFailure {
    ResidentCreateCode code;
    int system = 0;
};
// All access is handed to one serial loop before startup. The winning
// joiner releases the grants together after the loop and receipt gate drain.
// The provider objects themselves remain owned by their callers.
struct ResidentPorts {
    lease::access::exclusive_access<EffectPort> effects;
    lease::access::exclusive_access<Observer> observer;
    std::optional<lease::access::exclusive_access<OwnerWorkPort>> work{};
    std::optional<lease::access::exclusive_access<LoopService>> service{};
};
class ForegroundPin;
class Resident final {
  public:
    using Creation = std::variant<std::unique_ptr<Resident>, ResidentCreateFailure>;
    // Ports are stable, already-restored owners; they outlive stop_and_join.
    // No failure publishes an admission-capable resident.
    [[nodiscard]] static Creation create(Limits, ResidentPorts) noexcept;
    [[nodiscard]] static Creation create(Limits, ResidentPorts, ForegroundPin) noexcept;
    // Only the legacy exception-enabled C++ compatibility build exposes this
    // adapter. The live core and exception-disabled drivers use create().
    Resident(Limits, ResidentPorts);
    Resident(Resident const&) = delete;
    Resident& operator=(Resident const&) = delete;
    // Thread-safe ingress. queued is not admission. Full/closed/invalid/duplicate
    // transfers no input. Duplicate means a chat ID is already pending or owns
    // the live lease. Do not starve completion, cancellation or teardown behind
    // a full user queue. Bad identity/event ordering is diagnosed on reduction.
    Enqueue post(Event);
    AdmissionSubmission post_user_async(UserInput, ReceiptSink<UserAdmissionReceipt>);
    Enqueue post_registered_user(std::string message_id, std::uint64_t reference);
    Enqueue post_registered_body(history::RegisteredBody body, std::uint64_t reference);
    // Producer readiness is a coalesced hint, not an owner scan. Direct
    // event references reserve the independent owner-event capacity before
    // crossing into FF; a refused enqueue retains producer ownership.
    bool notify_sources();
    Enqueue post_owner_event(OwnerEventRef);
    // Control claims use the bounded event ingress and get one decision.
    // Matching release has independent capacity and remains legal while
    // quiescing. Abandonment is only for a vanished business owner.
    Enqueue release_control(ControlRelease);
    bool withdraw_control_claim(std::uint64_t reference);
    void abandon_control_owner();
    // Separate bounded deadline slots (queued_events), with cancellation
    // capacity independent of ordinary ingress. Both operations are safe on
    // producers; only the FF owner arms/expires native deadlines.
    Enqueue schedule_timer(TimerOffer);
    bool cancel_timer(std::uint64_t identity);
    AdmissionSubmission schedule_timer_async(TimerOffer, ReceiptSink<TimerAdmissionReceipt>);
    AdmissionSubmission cancel_timer_async(std::uint64_t identity,
                                           ReceiptSink<TimerCancellationReceipt>);
    std::uint64_t admission_revision() const noexcept;
    ControlFacts control_facts() const noexcept;
    std::optional<Lease> active_owner() const;
    std::optional<ControlLease> control_hold() const noexcept;
    View snapshot() const; // coherent value; never a live view or authority
    // Quiesce ingress and wake the native loop without waiting for effects.
    // The business owner must keep servicing outstanding effects until stopped.
    void request_stop();
    // Idempotent quiescence. Stop new admission, settle or diagnose owned work,
    // join all tasks/callbacks and the FF loop while the port is still alive.
    // Not called on its own loop. Destructor performs the same lifetime join.
    Drain stop_and_join();
    ~Resident();

  private:
    class State;
    class CreationKey {
        CreationKey() noexcept = default;
        friend class Resident;
    };

  public:
    Resident(CreationKey, std::unique_ptr<State>) noexcept;

  private:
    std::unique_ptr<State> state_;
};

} // namespace pal::native_v1
