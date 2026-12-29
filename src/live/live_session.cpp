#include "../kernel/foreground.hpp"
#include "live_session.hpp"
#ifdef PAL_NATIVE_HTTP
#include "http_bridge.hpp"
#include "websocket_bridge.hpp"
// The legacy Python-envelope marshaler is an explicit exception boundary.
// Its JSON DOM never crosses into the typed IR or model lane. Isolate its
// inline JSON ABI from the exception-free value library.
#ifdef JSON_NOEXCEPTION
#undef JSON_NOEXCEPTION
#define NLOHMANN_JSON_NAMESPACE nlohmann::pal_python_envelope
#define NLOHMANN_JSON_NAMESPACE_BEGIN                                                              \
    namespace nlohmann {                                                                           \
    inline namespace pal_python_envelope {
#define NLOHMANN_JSON_NAMESPACE_END                                                                \
    }                                                                                              \
    }
#endif
#include <nlohmann/json.hpp>
#endif
#include "pal_native/resident.hpp"
#include "../detail/effect_wire.hpp"

#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <map>
#include <atomic>
#include <thread>
#if __has_include(<flux_foundry/utility/concurrent_queues.h>)
#include <flux_foundry/utility/concurrent_queues.h>
#include <flux_foundry/utility/close_gate.h>
#else
#include <utility/concurrent_queues.h>
#include <utility/close_gate.h>
#endif
#include <system_error>
#include <unistd.h>

namespace pal::native_v1::live {
namespace {
using wire::quote;
using wire::join;

std::optional<std::uint64_t> canonical_reference(std::string_view reference) noexcept {
    if (reference.empty() || reference.front() == '0')
        return {};
    std::uint64_t value{};
    auto end = reference.data() + reference.size();
    auto parsed = std::from_chars(reference.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        return {};
    return value;
}

class WakePipe {
  public:
    WakePipe() {
        if (::pipe(fd_) != 0)
            throw std::system_error(errno, std::generic_category(), "resident wake pipe");
        try {
            for (int fd : fd_) {
                if (::fcntl(fd, F_SETFL, O_NONBLOCK) < 0 || ::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
                    throw std::system_error(errno, std::generic_category(), "resident wake flags");
            }
        } catch (...) {
            ::close(fd_[0]);
            ::close(fd_[1]);
            throw;
        }
    }
    ~WakePipe() {
        ::close(fd_[0]);
        ::close(fd_[1]);
    }
    WakePipe(WakePipe const&) = delete;
    int read_fd() const {
        return fd_[0];
    }
    void notify() noexcept {
        char byte = 1;
        for (;;) {
            if (::write(fd_[1], &byte, 1) == 1)
                return;
            if (errno == EINTR)
                continue;
            // A full pipe is already readable. Other errors violate ownership.
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            std::terminate();
        }
    }
    void clear() noexcept {
        char bytes[512];
        for (;;) {
            auto n = ::read(fd_[0], bytes, sizeof(bytes));
            if (n > 0 || (n < 0 && errno == EINTR))
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                return;
            std::terminate();
        }
    }

  private:
    int fd_[2];
};

std::string_view name(Enqueue value) {
    switch (value) {
    case Enqueue::queued:
        return "queued";
    case Enqueue::full:
        return "full";
    case Enqueue::closed:
        return "closed";
    case Enqueue::invalid:
        return "invalid";
    case Enqueue::duplicate:
        return "duplicate";
    }
    std::terminate();
}
std::string_view name(TurnKind value) {
    return value == TurnKind::chat ? "chat" : "background";
}
std::string_view name(Admission value) {
    switch (value) {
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
    std::terminate();
}
std::string_view name(BackgroundUnavailable value) {
    switch (value) {
    case BackgroundUnavailable::closing:
        return "closing";
    case BackgroundUnavailable::generation_exhausted:
        return "generation_exhausted";
    case BackgroundUnavailable::transition_rejected:
        return "transition_rejected";
    }
    std::terminate();
}
std::string_view name(TimerDisposition value) {
    switch (value) {
    case TimerDisposition::due:
        return "due";
    case TimerDisposition::cancelled:
        return "cancelled";
    case TimerDisposition::shutdown:
        return "shutdown";
    case TimerDisposition::unavailable:
        return "unavailable";
    }
    std::terminate();
}
std::string_view name(FaultKind value) {
    switch (value) {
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
    std::terminate();
}
std::string_view name(Extent value) {
    switch (value) {
    case Extent::not_applied:
        return "not_applied";
    case Extent::applied:
        return "applied";
    case Extent::uncertain:
        return "uncertain";
    }
    std::terminate();
}
std::string_view name(ClosePoint value) {
    switch (value) {
    case ClosePoint::saved:
        return "saved";
    case ClosePoint::degraded:
        return "degraded";
    case ClosePoint::unconfirmed:
        return "unconfirmed";
    case ClosePoint::not_attempted:
        return "not_attempted";
    }
    std::terminate();
}
std::string_view name(MemoryStatus value) {
    switch (value) {
    case MemoryStatus::closed:
        return "closed";
    case MemoryStatus::pending:
        return "pending";
    case MemoryStatus::unconfirmed:
        return "unconfirmed";
    }
    std::terminate();
}
std::string lease_json(Lease const& owner) {
    return join('{', '}',
                {"\"turn\":" + quote(owner.turn_id), "\"kind\":" + quote(name(owner.kind)),
                 "\"generation\":" + quote(std::to_string(owner.generation))});
}
std::string close_json(CloseCode const& close) {
    return join('{', '}',
                {"\"memory\":" + quote(name(close.memory)),
                 "\"checkpoint\":" + quote(name(close.checkpoint)),
                 "\"diagnostic\":" + (close.diagnostic ? quote(name(*close.diagnostic)) : "null")});
}
std::string receipt_json(std::uint64_t reference, BackgroundReceipt const& receipt) {
    std::string base = "{\"type\":\"background\",\"reference\":" + quote(std::to_string(reference));
    return std::visit(
        [&](auto const& r) -> std::string {
            using T = std::decay_t<decltype(r)>;
            if constexpr (std::is_same_v<T, BackgroundAdmitted>)
                return base + ",\"status\":\"admitted\",\"owner\":" + lease_json(r.owner) + '}';
            else if constexpr (std::is_same_v<T, BackgroundRefused>)
                return base + ",\"status\":\"refused\",\"reason\":" +
                       std::visit([](auto why) { return quote(name(why)); }, r.reason) + '}';
            else
                return base + ",\"status\":\"ended\",\"owner\":" + lease_json(r.owner) +
                       ",\"exit\":" + quote(wire::exit_name(r.exit)) +
                       ",\"close\":" + (r.close ? close_json(*r.close) : "null") + '}';
        },
        receipt);
}
std::string drain_report(Drain const& drain) {
    std::string faults = "[";
    for (auto const& fault : drain.unresolved) {
        if (faults.size() > 1)
            faults += ',';
        faults +=
            join('{', '}',
                 {"\"kind\":" + quote(name(fault.kind)), "\"extent\":" + quote(name(fault.extent)),
                  "\"diagnostic\":" + quote(fault.diagnostic)});
    }
    faults += ']';
    std::string fence = "null";
    if (drain.terminal_close) {
        auto const& close = *drain.terminal_close;
        fence = join('{', '}',
                     {"\"owner\":" + lease_json(close.original.owner),
                      "\"sequence\":" + quote(std::to_string(close.original.sequence)),
                      "\"reason\":" + quote(close.memory.reason),
                      "\"checkpoint\":" + quote(name(close.checkpoint))});
    }
    return join('{', '}',
                {drain.clean ? "\"clean\":true" : "\"clean\":false", "\"unresolved\":" + faults,
                 "\"terminal_close\":" + fence});
}
struct EffectReady {
    std::uint64_t attempt;
};
struct Cancel {
    Ticket ticket;
};
struct StopLatched {
    Lease owner;
};
struct Background {
    std::uint64_t reference;
    BackgroundReceipt receipt;
};
struct OwnerReady {
    std::uint64_t attempt;
};
struct DiscardOwner {
    OwnerEventRef event;
};
struct DiscardTimer {
    std::uint64_t reference;
};
struct ControlDecision {
    ControlLease requested;
    ControlClaimReceipt receipt;
};
struct ControlReleased {
    ControlLease owner;
    ControlReleaseDisposition disposition;
};
using Notice =
    std::variant<EffectReady, Cancel, StopLatched, Background, TimerReceipt, OwnerReady,
                 DiscardOwner, DiscardTimer, ControlDecision, ControlReleased, UserAdmissionValue>;
struct Pending {
    std::uint64_t attempt;
    Effect effect;
    bool issued = false;
};
struct PendingOwner {
    std::uint64_t attempt;
    OwnerWork work;
    bool issued = false;
};
// The FF resident is the sole producer and the business owner is the sole
// consumer. Allocate a power-of-two FF SPSC image at startup, not per notice.
using MailboxTransfer = std::variant<Pending, PendingOwner, Notice>;
class NoticeMailbox {
    struct Queue {
        virtual ~Queue() = default;
        virtual bool push(MailboxTransfer) noexcept = 0;
        virtual std::optional<MailboxTransfer> pop() noexcept = 0;
    };
    template <std::size_t N> struct Ring final : Queue {
        flux_foundry::spsc_queue<MailboxTransfer, N> queue;
        bool push(MailboxTransfer value) noexcept override {
            return queue.try_emplace(std::move(value));
        }
        std::optional<MailboxTransfer> pop() noexcept override {
            auto value = queue.try_pop();
            if (!value)
                return {};
            return value.steal();
        }
    };
    template <std::size_t N = 32> static std::unique_ptr<Queue> allocate(std::size_t capacity) {
        if (capacity <= N)
            return std::make_unique<Ring<N>>();
        if constexpr (N < (1u << 20))
            return allocate<N * 2>(capacity);
        else
            throw std::invalid_argument("native mailbox capacity exceeds supported bounded ring");
    }
    std::unique_ptr<Queue> queue_;

  public:
    void initialize(std::size_t capacity) {
        queue_ = allocate(capacity);
    }
    bool push(MailboxTransfer value) noexcept {
        return queue_->push(std::move(value));
    }
    std::optional<MailboxTransfer> pop() noexcept {
        return queue_->pop();
    }
};

std::string_view name(OwnerEventKind kind) {
    switch (kind) {
    case OwnerEventKind::user:
        return "user";
    case OwnerEventKind::control:
        return "control";
    case OwnerEventKind::ordinary:
        return "ordinary";
    }
    std::terminate();
}
OwnerEventKind owner_kind(std::string_view kind) {
    using enum OwnerEventKind;
    return wire::tag<OwnerEventKind>(
        kind, {{"user", user}, {"control", control}, {"ordinary", ordinary}});
}
std::string_view name(ControlWorkKind kind) {
    switch (kind) {
    case ControlWorkKind::idle_operation:
        return "idle_operation";
    case ControlWorkKind::context_change:
        return "context_change";
    case ControlWorkKind::memory_maintenance:
        return "memory_maintenance";
    case ControlWorkKind::reset:
        return "reset";
    case ControlWorkKind::temporary_turn:
        return "temporary_turn";
    }
    std::terminate();
}
ControlWorkKind control_kind(std::string_view kind) {
    using enum ControlWorkKind;
    return wire::tag<ControlWorkKind>(kind, {{"idle_operation", idle_operation},
                                             {"context_change", context_change},
                                             {"memory_maintenance", memory_maintenance},
                                             {"reset", reset},
                                             {"temporary_turn", temporary_turn}});
}
std::string_view name(ControlUnavailable reason) {
    using enum ControlUnavailable;
    switch (reason) {
    case closing:
        return "closing";
    case cancelled:
        return "cancelled";
    case stale:
        return "stale";
    case barrier:
        return "barrier";
    case active_turn:
        return "active_turn";
    case pending_users:
        return "pending_users";
    case pending_sources:
        return "pending_sources";
    case owner_busy:
        return "owner_busy";
    case unresolved_close:
        return "unresolved_close";
    }
    std::terminate();
}
bool same_control(ControlLease const& a, ControlLease const& b) {
    return a.reference == b.reference && a.kind == b.kind;
}
std::string control_json(ControlLease const& owner) {
    return join('{', '}',
                {"\"reference\":" + quote(std::to_string(owner.reference)),
                 "\"kind\":" + quote(name(owner.kind))});
}
OwnerEventBatch decode_batch(wire::JsonValue const& result, std::size_t capacity) {
    auto const& events = wire::as<wire::JsonArray>(wire::field(result, "events"), "events");
    if (events.size() > capacity)
        wire::malformed("owner event capacity");
    OwnerEventBatch batch{
        {}, wire::boolean(result, "more"), wire::boolean(result, "unscanned_users_possible")};
    batch.events.reserve(events.size());
    for (auto const& event : events)
        batch.events.push_back({wire::handle(wire::field(event, "reference"), "reference"),
                                owner_kind(wire::text(event, "kind"))});
    return batch;
}
template <class Op> OwnerTerminal<Op> decode_owner(Op const& op, std::string_view terminal) {
    try {
        auto result = wire::parse_terminal(terminal, "ok");
        if constexpr (std::is_same_v<Op, ScanSources>)
            return decode_batch(result, op.capacity);
        else if constexpr (std::is_same_v<Op, DispatchOwnerEvent>) {
            using enum OwnerDispatchDisposition;
            return OwnerDispatchResult{
                wire::tag<OwnerDispatchDisposition>(
                    wire::text(result, "disposition"),
                    {{"settled", settled}, {"retry", retry}, {"refused", refused}}),
                decode_batch(wire::field(result, "derived"), op.capacity)};
        } else
            return OwnerTimerResult{};
    } catch (wire::WireFault const& fault) {
        return fault.fault;
    } catch (std::exception const& error) {
        return Fault{FaultKind::schema, Extent::uncertain, error.what()};
    }
}

} // namespace

#ifdef PAL_NATIVE_HTTP
namespace {
struct TransportServices final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::LoopService, TransportServices> service_slot_{
        this};

  public:
    [[nodiscard]] auto bind_service() {
        return service_slot_.bind_service();
    }
    http::Bridge http;
    ws::Bridge websocket;
    bool attach(uv_loop_s* loop) noexcept {
        return http.attach(loop) && websocket.attach(loop);
    }
    void shutdown() noexcept {
        websocket.shutdown();
        http.shutdown();
    }
};
}
#endif

class LiveSession::State final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::EffectPort, State> effects_slot_{this};
    ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, State> observer_slot_{this};
    ::pal::native_v1::ResidentSlot<::pal::native_v1::OwnerWorkPort, State> work_slot_{this};

  public:
    [[nodiscard]] auto bind_effects() {
        return effects_slot_.bind_effects();
    }
    [[nodiscard]] auto bind_observer() {
        return observer_slot_.bind_observer();
    }
    [[nodiscard]] auto bind_work() {
        return work_slot_.bind_work();
    }
    State(unsigned users, unsigned events, bool owner_work, bool persistence_required,
          ForegroundPin foreground)
        : background_capacity_(static_cast<std::size_t>(events) * 2), timer_capacity_(events),
          persistence_required_(persistence_required) {
        if (!users || !events ||
            std::size_t(events) > (std::numeric_limits<std::size_t>::max() - 12) / 7)
            throw std::invalid_argument("invalid live resident limits");
        // Two reserved notifications per transferred background offer, one
        // effect, one cancellation and spare room for a racing completion.
        auto capacity = background_capacity_ + 5 * timer_capacity_ + 12;
        queue_.reserve(capacity);
        mailbox_.initialize(capacity);
        ResidentPorts ports{bind_effects(), bind_observer()};
        if (owner_work)
            ports.work.emplace(bind_work());
#ifdef PAL_NATIVE_HTTP
        transport_ = std::make_unique<TransportServices>();
        ports.service.emplace(transport_->bind_service());
#endif
        auto created =
            Resident::create(Limits{users, events, 1}, std::move(ports), std::move(foreground));
        if (auto* failure = std::get_if<ResidentCreateFailure>(&created))
            throw std::runtime_error("resident initialization refused: " +
                                     std::to_string(static_cast<unsigned>(failure->code)) + "/" +
                                     std::to_string(failure->system));
        resident_ = std::move(std::get<std::unique_ptr<Resident>>(created));
    }
    ~State() {
        abandon_owner();
    }
    void abandon_owner() {
        // Lifetime teardown is an external boundary. Fence producers before
        // moving the accepted but not-yet-exposed owning effects.
        if (abandoned_.exchange(true, std::memory_order_acq_rel))
            return;
        (void)producer_gate_.request_close();
        while (!producer_gate_.drained())
            std::this_thread::yield();
        collect_transfers();
        auto abandoned = std::move(pending_);
        pending_.reset();
        auto abandoned_owner = std::move(pending_owner_);
        pending_owner_.reset();
        effect_credit_.store(false, std::memory_order_release);
        owner_credit_.store(false, std::memory_order_release);
        if (resident_)
            resident_->abandon_control_owner();
        if (abandoned) {
            settle_fault(abandoned->effect,
                         {FaultKind::transport,
                          abandoned->issued ? Extent::uncertain : Extent::not_applied,
                          "business owner abandoned live effect"});
        }
        if (abandoned_owner) {
            std::visit(
                [&](auto& request) {
                    request.finish(
                        Fault{FaultKind::transport,
                              abandoned_owner->issued ? Extent::uncertain : Extent::not_applied,
                              "business owner abandoned owner work"});
                },
                abandoned_owner->work);
        }
        if (resident_)
            (void)resident_->stop_and_join();
    }
    int fd() const {
        return wake_.read_fd();
    }
    bool supports_compaction() const noexcept {
        return true;
    }
    bool requires_persistence() const noexcept {
        return persistence_required_;
    }
#ifdef PAL_NATIVE_HTTP
    http::Bridge& http_bridge() {
        return transport_->http;
    }
    ws::Bridge& ws_bridge() {
        return transport_->websocket;
    }
#endif
    Resident& resident() {
        return *resident_;
    }
    Resident const& resident() const {
        return *resident_;
    }

    AdmissionSubmission submit_user_async(UserInput input, std::uint64_t reference) {
        require_consumer();
        if (abandoned_.load(std::memory_order_acquire) || stopped_.load(std::memory_order_acquire))
            return AdmissionSubmission::closed;
        if (user_admissions_.contains(reference))
            return AdmissionSubmission::invalid;
        if (user_admissions_.size() >= timer_capacity_)
            return AdmissionSubmission::full;
        user_admissions_.insert(reference);
        auto result = resident().post_user_async(
            std::move(input), ::pal::native_v1::ReceiptSink<::pal::native_v1::UserAdmissionReceipt>{
                                  [this, reference](UserAdmissionReceipt receipt) noexcept {
                                      return push(UserAdmissionValue{reference, receipt.outcome})
                                                 ? ReceiptDelivery::delivered
                                                 : ReceiptDelivery::refused;
                                  }});
        if (result != AdmissionSubmission::queued)
            user_admissions_.erase(reference);
        return result;
    }
    Enqueue submit(Effect effect) noexcept {
        if (!producer_gate_.try_acquire())
            return Enqueue::closed;
        ProducerCredit participant{producer_gate_};
        if (effect_credit_.exchange(true, std::memory_order_acq_rel))
            return Enqueue::full;
        if (next_attempt_ == std::numeric_limits<std::uint64_t>::max()) {
            effect_credit_.store(false, std::memory_order_release);
            return Enqueue::closed;
        }
        auto attempt = ++next_attempt_;
        publish(MailboxTransfer(Pending{attempt, std::move(effect)}));
        return Enqueue::queued;
    }
    Enqueue submit_owner_work(OwnerWork work) noexcept {
        if (!producer_gate_.try_acquire())
            return Enqueue::closed;
        ProducerCredit participant{producer_gate_};
        if (owner_credit_.exchange(true, std::memory_order_acq_rel))
            return Enqueue::full;
        auto attempt = std::visit([](auto const& request) { return request.attempt; }, work);
        publish(MailboxTransfer(PendingOwner{attempt, std::move(work)}));
        return Enqueue::queued;
    }
    void discard_owner_event(OwnerEventRef event) noexcept {
        (void)push(DiscardOwner{event});
    }
    void discard_timer_callback(std::uint64_t reference) noexcept {
        (void)push(DiscardTimer{reference});
    }
    void cancel_generation(Ticket ticket) noexcept {
        (void)push(Cancel{ticket});
    }
    void stop_latched(Lease owner) noexcept {
        (void)push(StopLatched{owner});
    }
    void observe(Trace) noexcept {} // no synthetic evidence lane
    void view_changed() noexcept {
        if (!producer_gate_.try_acquire())
            return;
        ProducerCredit participant{producer_gate_};
        if (!changed_pending_.exchange(true, std::memory_order_acq_rel))
            wake_.notify();
    }
    void stopped() noexcept {
        stopped_.store(true, std::memory_order_release);
        if (!producer_gate_.try_acquire())
            return;
        ProducerCredit participant{producer_gate_};
        stopped_pending_.store(true, std::memory_order_release);
        wake_.notify();
    }
    Enqueue offer(std::string turn, std::uint64_t reference) {
        require_consumer();
        {
            if (offers_.count(reference))
                return Enqueue::invalid;
            if (background_reserved_.load(std::memory_order_acquire) + 2 > background_capacity_)
                return Enqueue::full;
            offers_.insert(reference);
            background_reserved_.fetch_add(2, std::memory_order_acq_rel);
        }
        Enqueue result;
        try {
            result = resident().post(BackgroundOffer{
                {std::move(turn), reference},
                ::pal::native_v1::ReceiptSink<BackgroundReceipt>{
                    [this, reference](BackgroundReceipt receipt) noexcept {
                        // Refusal uses only one of the two reserved receipts.
                        if (std::holds_alternative<BackgroundRefused>(receipt))
                            background_reserved_.fetch_sub(1, std::memory_order_acq_rel);
                        return push(Background{reference, std::move(receipt)})
                                   ? ReceiptDelivery::delivered
                                   : ReceiptDelivery::refused;
                    }}});
        } catch (...) {
            offers_.erase(reference);
            background_reserved_.fetch_sub(2, std::memory_order_acq_rel);
            throw;
        }
        if (result != Enqueue::queued) {
            offers_.erase(reference);
            background_reserved_.fetch_sub(2, std::memory_order_acq_rel);
        }
        return result;
    }
    Enqueue schedule_timer(std::uint64_t reference, std::uint64_t delay_ms) {
        require_consumer();
        {
            if (stopped_.load(std::memory_order_acquire) ||
                abandoned_.load(std::memory_order_acquire))
                return Enqueue::closed;
            if (timer_receipts_.count(reference))
                return Enqueue::invalid;
            if (timer_receipts_.size() >= timer_capacity_)
                return Enqueue::full;
            timer_receipts_.emplace(reference, false);
        }
        Enqueue result;
        try {
            result = resident().schedule_timer(TimerOffer{
                reference, delay_ms,
                ::pal::native_v1::ReceiptSink<TimerReceipt>{[this](TimerReceipt receipt) noexcept {
                    return push(receipt) ? ReceiptDelivery::delivered : ReceiptDelivery::refused;
                }}});
        } catch (...) {
            timer_receipts_.erase(reference);
            throw;
        }
        if (result != Enqueue::queued) {
            timer_receipts_.erase(reference);
        }
        return result;
    }
    bool ack_timer(std::uint64_t reference) {
        require_consumer();
        auto found = timer_receipts_.find(reference);
        if (found == timer_receipts_.end() || !found->second)
            return false;
        timer_receipts_.erase(found);
        return true;
    }
    Enqueue claim_control(ControlLease requested, std::uint64_t origin) {
        require_consumer();
        {
            if (stopped_.load(std::memory_order_acquire) ||
                abandoned_.load(std::memory_order_acquire))
                return Enqueue::closed;
            if (control_claims_.count(requested.reference))
                return Enqueue::invalid;
            if (control_claims_.size() >= timer_capacity_)
                return Enqueue::full;
            control_claims_.insert(requested.reference);
        }
        Enqueue result;
        try {
            result = resident().post(
                ControlOffer{requested, origin,
                             ::pal::native_v1::ReceiptSink<ControlClaimReceipt>{
                                 [this, requested](ControlClaimReceipt receipt) noexcept {
                                     return push(ControlDecision{requested, std::move(receipt)})
                                                ? ReceiptDelivery::delivered
                                                : ReceiptDelivery::refused;
                                 }}});
        } catch (...) {
            control_claims_.erase(requested.reference);
            throw;
        }
        if (result != Enqueue::queued) {
            control_claims_.erase(requested.reference);
        }
        return result;
    }
    Enqueue release_control(ControlLease owner, bool reset_committed = false) {
        require_consumer();
        bool const temporary = owner.kind == ControlWorkKind::temporary_turn;
        auto& exposed = temporary ? exposed_temporary_ : exposed_hold_;
        auto& pending = temporary ? temporary_release_pending_ : control_release_pending_;
        {
            if (!exposed || !same_control(*exposed, owner))
                return Enqueue::invalid;
            if (pending)
                return Enqueue::full;
            pending = true;
        }
        Enqueue result;
        try {
            result = resident().release_control(
                ControlRelease{owner,
                               ::pal::native_v1::ReceiptSink<ControlReleaseDisposition>{
                                   [this, owner](ControlReleaseDisposition disposition) noexcept {
                                       return push(ControlReleased{owner, disposition})
                                                  ? ReceiptDelivery::delivered
                                                  : ReceiptDelivery::refused;
                                   }},
                               reset_committed});
        } catch (...) {
            pending = false;
            throw;
        }
        if (result != Enqueue::queued) {
            pending = false;
        }
        return result;
    }
    std::string drain_json() {
        require_consumer();
        collect_transfers();
        DrainGuard guard{wake_};
        std::string out = "[";
        auto append = [&](std::string const& value) {
            if (out.size() > 1)
                out += ',';
            out += value;
        };
        // Encode before consuming any notice. A failed allocation leaves the
        // precise same readable mailbox and no exposed effect attempt.
        for (auto const& notice : queue_) {
            std::visit(
                [&](auto const& value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, EffectReady>) {
                        if (!pending_ || pending_->attempt != value.attempt)
                            std::terminate();
                        auto encoded = std::visit(
                            [&](auto const& request) { return wire::encode(request, round_); },
                            pending_->effect);
                        append(
                            "{\"type\":\"effect\",\"attempt\":" +
                            quote(std::to_string(value.attempt)) +
                            ",\"operation\":" + quote(encoded.operation) + ",\"owner\":" +
                            std::visit([](auto const& req) { return lease_json(req.ticket.owner); },
                                       pending_->effect) +
                            ",\"args\":" + encoded.arguments + '}');
                    } else if constexpr (std::is_same_v<T, Cancel>) {
                        append("{\"type\":\"cancel\",\"owner\":" + lease_json(value.ticket.owner) +
                               ",\"sequence\":" + quote(std::to_string(value.ticket.sequence)) +
                               '}');
                    } else if constexpr (std::is_same_v<T, StopLatched>) {
                        append("{\"type\":\"stop_latched\",\"owner\":" + lease_json(value.owner) +
                               '}');
                    } else if constexpr (std::is_same_v<T, Background>) {
                        append(receipt_json(value.reference, value.receipt));
                    } else if constexpr (std::is_same_v<T, TimerReceipt>) {
                        append("{\"type\":\"timer\",\"reference\":" +
                               quote(std::to_string(value.identity)) +
                               ",\"status\":" + quote(name(value.disposition)) + '}');
                    } else if constexpr (std::is_same_v<T, OwnerReady>) {
                        if (!pending_owner_ || pending_owner_->attempt != value.attempt)
                            std::terminate();
                        auto base = "{\"type\":\"owner_work\",\"attempt\":" +
                                    quote(std::to_string(value.attempt));
                        std::visit(
                            [&](auto const& request) {
                                using Op = std::decay_t<decltype(request.input)>;
                                auto const& op = request.input;
                                if constexpr (std::is_same_v<Op, ScanSources>)
                                    append(base + ",\"operation\":\"scan_sources\",\"capacity\":" +
                                           std::to_string(op.capacity) + '}');
                                else if constexpr (std::is_same_v<Op, DispatchOwnerEvent>)
                                    append(base +
                                           ",\"operation\":\"dispatch_event\",\"capacity\":" +
                                           std::to_string(op.capacity) + ",\"reference\":" +
                                           quote(std::to_string(op.event.reference)) +
                                           ",\"kind\":" + quote(name(op.event.kind)) + '}');
                                else
                                    append(base +
                                           ",\"operation\":\"timer_callback\",\"reference\":" +
                                           quote(std::to_string(op.reference)) + '}');
                            },
                            pending_owner_->work);
                    } else if constexpr (std::is_same_v<T, DiscardOwner>) {
                        append("{\"type\":\"discard_owner_event\",\"reference\":" +
                               quote(std::to_string(value.event.reference)) +
                               ",\"kind\":" + quote(name(value.event.kind)) + '}');
                    } else if constexpr (std::is_same_v<T, DiscardTimer>) {
                        append("{\"type\":\"discard_timer_callback\",\"reference\":" +
                               quote(std::to_string(value.reference)) + '}');
                    } else if constexpr (std::is_same_v<T, ControlDecision>) {
                        auto base = "{\"type\":\"control_claim\",\"owner\":" +
                                    control_json(value.requested);
                        if (auto const* refusal = std::get_if<ControlRefused>(&value.receipt))
                            append(base + ",\"status\":\"refused\",\"reason\":" +
                                   quote(name(refusal->reason)) + '}');
                        else
                            append(base + ",\"status\":\"claimed\"}");
                    } else if constexpr (std::is_same_v<T, UserAdmissionValue>) {
                        append("{\"type\":\"user_admission\",\"reference\":" +
                               quote(std::to_string(value.reference)) +
                               ",\"status\":" + quote(name(value.outcome)) + '}');
                    } else {
                        append("{\"type\":\"control_release\",\"owner\":" +
                               control_json(value.owner) + ",\"status\":" +
                               quote(value.disposition == ControlReleaseDisposition::released
                                         ? "released"
                                         : "stale") +
                               '}');
                    }
                },
                notice);
        }
        if (changed_)
            append("{\"type\":\"changed\"}");
        if (stopped_notice_)
            append("{\"type\":\"stopped\"}");
        out += ']';
        consume_notices();
        guard.committed = true;
        return out;
    }
    NoticeBatchValue drain_values() {
        require_consumer();
        collect_transfers();
        DrainGuard guard{wake_};
        NoticeBatchValue out;
        out.notices.reserve(queue_.size() + 2);
        for (auto const& notice : queue_) {
            std::visit(
                [&](auto const& value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, EffectReady>) {
                        if (!pending_ || pending_->attempt != value.attempt)
                            std::terminate();
                        std::visit(
                            [&](auto const& request) {
                                out.notices.emplace_back(
                                    EffectNoticeValue{value.attempt, request.ticket, round_,
                                                      EffectInputValue{request.input}});
                            },
                            pending_->effect);
                    } else if constexpr (std::is_same_v<T, Cancel>)
                        out.notices.emplace_back(CancelNoticeValue{value.ticket});
                    else if constexpr (std::is_same_v<T, StopLatched>)
                        out.notices.emplace_back(StopNoticeValue{value.owner});
                    else if constexpr (std::is_same_v<T, Background>)
                        out.notices.emplace_back(
                            BackgroundNoticeValue{value.reference, value.receipt});
                    else if constexpr (std::is_same_v<T, TimerReceipt>)
                        out.notices.emplace_back(value);
                    else if constexpr (std::is_same_v<T, OwnerReady>) {
                        if (!pending_owner_ || pending_owner_->attempt != value.attempt)
                            std::terminate();
                        std::visit(
                            [&](auto const& request) {
                                out.notices.emplace_back(OwnerNoticeValue{
                                    value.attempt, OwnerInputValue{request.input}});
                            },
                            pending_owner_->work);
                    } else if constexpr (std::is_same_v<T, DiscardOwner>)
                        out.notices.emplace_back(DiscardOwnerValue{value.event});
                    else if constexpr (std::is_same_v<T, DiscardTimer>)
                        out.notices.emplace_back(DiscardTimerValue{value.reference});
                    else if constexpr (std::is_same_v<T, ControlDecision>)
                        out.notices.emplace_back(ControlClaimValue{value.requested, value.receipt});
                    else if constexpr (std::is_same_v<T, ControlReleased>)
                        out.notices.emplace_back(
                            ControlReleaseValue{value.owner, value.disposition});
                    else if constexpr (std::is_same_v<T, UserAdmissionValue>)
                        out.notices.emplace_back(value);
                },
                notice);
        }
        if (changed_)
            out.notices.emplace_back(ChangedValue{});
        if (stopped_notice_)
            out.notices.emplace_back(StoppedValue{});
        consume_notices();
        guard.committed = true;
        return out;
    }
    // One owner-local exposure commit for both representations.
    void consume_notices() {
        for (auto const& notice : queue_) {
            if (std::holds_alternative<EffectReady>(notice))
                pending_->issued = true;
            if (std::holds_alternative<OwnerReady>(notice))
                pending_owner_->issued = true;
            if (auto const* b = std::get_if<Background>(&notice)) {
                background_reserved_.fetch_sub(1, std::memory_order_acq_rel);
                if (!std::holds_alternative<BackgroundAdmitted>(b->receipt))
                    offers_.erase(b->reference);
            }
            if (auto const* t = std::get_if<TimerReceipt>(&notice))
                timer_receipts_.at(t->identity) = true;
            if (auto const* u = std::get_if<UserAdmissionValue>(&notice))
                if (user_admissions_.erase(u->reference) != 1)
                    std::terminate();
            if (auto const* c = std::get_if<ControlDecision>(&notice)) {
                control_claims_.erase(c->requested.reference);
                if (auto const* held = std::get_if<ControlClaimed>(&c->receipt)) {
                    (held->owner.kind == ControlWorkKind::temporary_turn ? exposed_temporary_
                                                                         : exposed_hold_) =
                        held->owner;
                }
            }
            if (auto const* r = std::get_if<ControlReleased>(&notice)) {
                bool const temporary = r->owner.kind == ControlWorkKind::temporary_turn;
                auto& exposed = temporary ? exposed_temporary_ : exposed_hold_;
                if (r->disposition == ControlReleaseDisposition::released && exposed &&
                    same_control(*exposed, r->owner))
                    exposed.reset();
                (temporary ? temporary_release_pending_ : control_release_pending_) = false;
            }
        }
        queue_.clear();
        changed_ = false;
        stopped_notice_ = false;
        // The wake was cleared before collecting transfers. A racing producer
        // publishes another wake, even if its notice was already included.
    }
    template <class Decode> bool complete_with(std::uint64_t attempt, Decode decode) {
        require_consumer();
        std::optional<Pending> work;
        {
            if (!pending_ || !pending_->issued || pending_->attempt != attempt)
                return false;
            work = std::move(pending_);
            pending_.reset();
            effect_credit_.store(false, std::memory_order_release);
        }
        std::visit(
            [&](auto& request) {
                using Op = std::decay_t<decltype(request.input)>;
                // The terminal decoder takes the pending operation. Keep just the
                // round fact needed to advance a confirmed seal.
                bool batch = false;
                if constexpr (std::is_same_v<Op, SealRound>)
                    batch = std::holds_alternative<BatchRef>(request.input.round);
                auto outcome = decode(std::move(request.input));
                if constexpr (std::is_same_v<Op, SealRound>) {
                    if (std::holds_alternative<Point>(outcome) && batch) {
                        if (round_ == std::numeric_limits<std::uint64_t>::max())
                            std::terminate();
                        ++round_;
                    }
                }
                if constexpr (std::is_same_v<Op, Generate>) {
                    auto const* result = std::get_if<Generate::Result>(&outcome);
                    if (result && std::holds_alternative<NeedsCompaction>(*result)) {
                        if (round_ != std::numeric_limits<std::uint64_t>::max())
                            ++round_;
                    }
                }
                request.finish(std::move(outcome));
            },
            work->effect);
        return true;
    }
    bool complete(std::uint64_t attempt, std::string_view terminal) {
        return complete_with(attempt, [terminal](auto const& input) {
            using Op = std::decay_t<decltype(input)>;
            try {
                return wire::decode(input, terminal);
            } catch (std::exception const& error) {
                return wire::fault_terminal<Op>(
                    {FaultKind::schema, Extent::uncertain, error.what()});
            }
        });
    }
    bool complete_effect_value(std::uint64_t attempt, EffectReceiptValue receipt) {
        return complete_with(attempt, [receipt = std::move(receipt)](auto input) mutable {
            return ResidentReceipts::terminal_value(std::move(input), std::move(receipt));
        });
    }
    template <class Decode> bool complete_owner_with(std::uint64_t attempt, Decode decode) {
        require_consumer();
        std::optional<PendingOwner> work;
        {
            if (!pending_owner_ || !pending_owner_->issued || pending_owner_->attempt != attempt)
                return false;
            work = std::move(pending_owner_);
            pending_owner_.reset();
            owner_credit_.store(false, std::memory_order_release);
        }
        std::visit([&](auto& request) { request.finish(decode(request.input)); }, work->work);
        return true;
    }
    bool complete_owner(std::uint64_t attempt, std::string_view terminal) {
        return complete_owner_with(
            attempt, [terminal](auto const& input) { return decode_owner(input, terminal); });
    }
    bool complete_owner_value(std::uint64_t attempt, OwnerReceiptValue receipt) {
        return complete_owner_with(attempt,
                                   [receipt = std::move(receipt)](auto const& input) mutable {
                                       return terminal_owner_value(input, std::move(receipt));
                                   });
    }
    std::string joined() {
        if (!stopped_.load(std::memory_order_acquire))
            throw std::logic_error("resident has not stopped; keep serving its mailbox");
        return drain_report(resident().stop_and_join());
    }

  private:
    struct ProducerCredit {
        flux_foundry::detail::close_gate& gate;
        ~ProducerCredit() noexcept {
            gate.release();
        }
    };
    struct DrainGuard {
        WakePipe& wake;
        bool committed = false;
        ~DrainGuard() noexcept {
            if (!committed)
                wake.notify();
        }
    };
    void require_consumer() const {
        if (consumer_ != std::this_thread::get_id())
            throw std::logic_error("native mailbox operation requires its business owner");
    }
    void publish(MailboxTransfer value) noexcept {
#ifndef NDEBUG
        // SPSC's producer identity is an explicit contract. The marker is
        // an identity only, never a borrowed pointer to another thread.
        static thread_local unsigned marker;
        auto current = reinterpret_cast<std::uintptr_t>(&marker);
        std::uintptr_t expected = 0;
        if (!producer_identity_.compare_exchange_strong(expected, current,
                                                        std::memory_order_relaxed) &&
            expected != current)
            std::terminate();
#endif
        if (!mailbox_.push(std::move(value)))
            std::terminate(); // capacity reserved before transfer
        wake_.notify();
    }
    template <class T> bool push(T value) noexcept {
        if (!producer_gate_.try_acquire())
            return false;
        ProducerCredit participant{producer_gate_};
        publish(MailboxTransfer(Notice(std::move(value))));
        return true;
    }
    void collect_transfers() noexcept {
        // Clear before acquiring publications. A producer racing the drain
        // writes a fresh byte; an early-consumed notification is harmless.
        wake_.clear();
        changed_ = changed_pending_.exchange(false, std::memory_order_acq_rel) || changed_;
        stopped_notice_ =
            stopped_pending_.exchange(false, std::memory_order_acq_rel) || stopped_notice_;
        while (auto item = mailbox_.pop()) {
            if (queue_.size() == queue_.capacity())
                std::terminate();
            if (auto* effect = std::get_if<Pending>(&*item)) {
                if (pending_)
                    std::terminate();
                if (std::holds_alternative<Request<Open>>(effect->effect) ||
                    std::holds_alternative<Request<OpenBackground>>(effect->effect))
                    round_ = 1;
                auto attempt = effect->attempt;
                pending_.emplace(std::move(*effect));
                queue_.emplace_back(EffectReady{attempt});
            } else if (auto* work = std::get_if<PendingOwner>(&*item)) {
                if (pending_owner_)
                    std::terminate();
                auto attempt = work->attempt;
                pending_owner_.emplace(std::move(*work));
                queue_.emplace_back(OwnerReady{attempt});
            } else
                queue_.push_back(std::move(std::get<Notice>(*item)));
        }
    }
    static void settle_fault(Effect& effect, Fault fault) {
        std::visit(
            [&](auto& request) {
                using Op = std::decay_t<decltype(request.input)>;
                request.finish(wire::fault_terminal<Op>(std::move(fault)));
            },
            effect);
    }
    WakePipe wake_;
    NoticeMailbox mailbox_;
    flux_foundry::detail::close_gate producer_gate_;
    const std::thread::id consumer_ = std::this_thread::get_id();
    std::atomic<bool> effect_credit_{false}, owner_credit_{false};
#ifndef NDEBUG
    std::atomic<std::uintptr_t> producer_identity_{0};
#endif
    std::atomic<bool> changed_pending_{false}, stopped_pending_{false}, stopped_{false},
        abandoned_{false};
    std::size_t const background_capacity_;
    std::size_t const timer_capacity_;
    bool const persistence_required_;
    std::atomic<std::size_t> background_reserved_{0};
    std::set<std::uint64_t> offers_;
    // False until drain exposed the terminal; true until owner ack. Even a
    // slow owner cannot accumulate an unbounded queue of due callbacks.
    std::map<std::uint64_t, bool> timer_receipts_;
    std::vector<Notice> queue_;
    std::optional<Pending> pending_;
    std::optional<PendingOwner> pending_owner_;
    std::set<std::uint64_t> control_claims_;
    std::set<std::uint64_t> user_admissions_;
    std::optional<ControlLease> exposed_hold_;
    std::optional<ControlLease> exposed_temporary_;
    bool control_release_pending_ = false;
    bool temporary_release_pending_ = false;
    std::uint64_t next_attempt_ = 0, round_ = 1;
    bool changed_ = false, stopped_notice_ = false;
#ifdef PAL_NATIVE_HTTP
    std::unique_ptr<TransportServices> transport_;
#endif
    std::unique_ptr<Resident> resident_; // destroyed before its observer/port state
};

LiveSession::LiveSession(unsigned users, unsigned events) : LiveSession(users, events, false) {}
LiveSession::LiveSession(unsigned users, unsigned events, bool owner_work)
    : LiveSession(users, events, owner_work, true) {}
LiveSession::LiveSession(unsigned users, unsigned events, bool owner_work,
                         bool persistence_required)
    : LiveSession(users, events, owner_work, persistence_required, {}) {}
LiveSession::LiveSession(unsigned users, unsigned events, bool owner_work,
                         bool persistence_required, ForegroundPin foreground)
    : state_(std::make_unique<State>(users, events, owner_work, persistence_required,
                                     std::move(foreground))) {}
LiveSession::~LiveSession() = default;
void LiveSession::abandon_owner() {
    state_->abandon_owner();
}
int LiveSession::wake_fd() const {
    return state_->fd();
}
std::string LiveSession::post_user(std::string const& id, std::string const& text,
                                   std::string const& binding) {
    if (binding.empty())
        return "invalid";
    return std::string(name(state_->resident().post(UserInput{id, text, binding})));
}
std::string LiveSession::post_user_reference(std::string const& id, std::string const& reference) {
    auto number = canonical_reference(reference);
    if (!number)
        return "invalid";
    return std::string(name(state_->resident().post_registered_user(id, *number)));
}
std::string LiveSession::post_registered_body(std::string const& reference,
                                              history::RegisteredBody body) {
    auto number = canonical_reference(reference);
    if (!number)
        return "invalid";
    return std::string(name(state_->resident().post_registered_body(std::move(body), *number)));
}
static std::string_view admission_submission_name(AdmissionSubmission value) noexcept {
    switch (value) {
    case AdmissionSubmission::queued:
        return "queued";
    case AdmissionSubmission::full:
        return "full";
    case AdmissionSubmission::closed:
        return "closed";
    case AdmissionSubmission::invalid:
        return "invalid";
    }
    std::terminate();
}
std::string LiveSession::post_user_reference_async(std::string const& id,
                                                   std::string const& reference) {
    auto number = canonical_reference(reference);
    if (!number || !*number || id.empty())
        return "invalid";
    return std::string(admission_submission_name(
        state_->submit_user_async(UserInput{id, std::nullopt, reference}, *number)));
}
std::string LiveSession::post_registered_body_async(std::string const& reference,
                                                    history::RegisteredBody body) {
    auto number = canonical_reference(reference);
    if (!number || !*number || !body || body->event_id.empty())
        return "invalid";
    return std::string(admission_submission_name(state_->submit_user_async(
        UserInput{body->event_id, std::nullopt, reference, std::move(body)}, *number)));
}
std::string LiveSession::offer_background(std::string const& turn, std::string const& reference) {
    try {
        return std::string(name(state_->offer(turn, wire::decimal_id(reference))));
    } catch (std::invalid_argument const&) {
        return "invalid";
    }
}
std::string LiveSession::interrupt(std::string const& turn, std::string const& kind,
                                   std::string const& generation) {
    if (kind != "chat" && kind != "background")
        return "invalid";
    try {
        return std::string(name(state_->resident().post(
            Interrupt{{turn, kind == "chat" ? TurnKind::chat : TurnKind::background,
                       wire::decimal_id(generation)}})));
    } catch (std::invalid_argument const&) {
        return "invalid";
    }
}
std::string LiveSession::barrier(std::string const& name_, bool enabled) {
    return std::string(name(state_->resident().post(Barrier{name_, enabled})));
}
std::string LiveSession::set_serving(bool enabled) {
    return std::string(name(state_->resident().post(SetServing{enabled})));
}
std::string LiveSession::schedule_timer(std::string const& reference, std::string const& delay_ms) {
    try {
        std::uint64_t delay = 0;
        auto const* end = delay_ms.data() + delay_ms.size();
        auto parsed = std::from_chars(delay_ms.data(), end, delay);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
            return "invalid";
        return std::string(name(state_->schedule_timer(wire::decimal_id(reference), delay)));
    } catch (std::invalid_argument const&) {
        return "invalid";
    }
}
bool LiveSession::cancel_timer(std::string const& reference) {
    try {
        return state_->resident().cancel_timer(wire::decimal_id(reference));
    } catch (std::invalid_argument const&) {
        return false;
    }
}
bool LiveSession::ack_timer(std::string const& reference) {
    try {
        return state_->ack_timer(wire::decimal_id(reference));
    } catch (std::invalid_argument const&) {
        return false;
    }
}
bool LiveSession::notify_sources() {
    return state_->resident().notify_sources();
}
std::string LiveSession::post_owner_event(std::string const& ref, std::string const& kind) {
    try {
        return std::string(
            name(state_->resident().post_owner_event({wire::decimal_id(ref), owner_kind(kind)})));
    } catch (std::invalid_argument const&) {
        return "invalid";
    } catch (wire::WireFault const&) {
        return "invalid";
    }
}
bool LiveSession::complete_owner_work(std::string const& attempt, std::string const& terminal) {
    try {
        return state_->complete_owner(wire::decimal_id(attempt), terminal);
    } catch (std::invalid_argument const&) {
        return false;
    }
}
bool LiveSession::complete_owner_value(std::string const& attempt, OwnerReceiptValue receipt) {
    std::uint64_t identity = 0;
    auto end = attempt.data() + attempt.size();
    auto parsed = std::from_chars(attempt.data(), end, identity);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !identity)
        return false;
    return state_->complete_owner_value(identity, std::move(receipt));
}
std::string LiveSession::claim_control(std::string const& reference, std::string const& kind,
                                       std::string const& origin) {
    try {
        return std::string(
            name(state_->claim_control({wire::decimal_id(reference), control_kind(kind)},
                                       origin == "0" ? 0 : wire::decimal_id(origin))));
    } catch (std::invalid_argument const&) {
        return "invalid";
    } catch (wire::WireFault const&) {
        return "invalid";
    }
}
std::string LiveSession::release_control(std::string const& reference, std::string const& kind) {
    try {
        return std::string(
            name(state_->release_control({wire::decimal_id(reference), control_kind(kind)})));
    } catch (std::invalid_argument const&) {
        return "invalid";
    } catch (wire::WireFault const&) {
        return "invalid";
    }
}
bool LiveSession::withdraw_control_claim(std::string const& reference) {
    try {
        return state_->resident().withdraw_control_claim(wire::decimal_id(reference));
    } catch (std::invalid_argument const&) {
        return false;
    }
}
std::string LiveSession::release_reset(std::string const& reference, bool committed) {
    try {
        return std::string(name(state_->release_control(
            {wire::decimal_id(reference), ControlWorkKind::reset}, committed)));
    } catch (std::invalid_argument const&) {
        return "invalid";
    }
}
std::uint64_t LiveSession::admission_revision() const noexcept {
    return state_->resident().admission_revision();
}
ControlFacts LiveSession::control_facts() const noexcept {
    return state_->resident().control_facts();
}
ActiveOwnerValue LiveSession::active_owner() const {
    return {state_->resident().active_owner()};
}
bool LiveSession::control_matches(std::string const& reference,
                                  std::string const& kind) const noexcept {
    auto hold = state_->resident().control_hold();
    return hold && canonical_reference(reference) == hold->reference && name(hold->kind) == kind;
}
bool LiveSession::control_probe(ControlProbe query) const noexcept {
    auto facts = control_facts();
    switch (query) {
    case ControlProbe::memory_maintenance:
        return facts.memory_maintenance;
    case ControlProbe::queued_inputs:
        return facts.queued_inputs != 0;
    case ControlProbe::compaction_active:
        return facts.compaction_active;
    case ControlProbe::background_eligible:
        return facts.background_eligible;
    case ControlProbe::effects_drained:
        return facts.effects_drained;
    }
    std::terminate();
}
View LiveSession::snapshot_value() const {
    return state_->resident().snapshot();
}
std::string LiveSession::snapshot_json() const {
    auto view = state_->resident().snapshot();
    std::string barriers = "[";
    for (auto const& b : view.barriers) {
        if (barriers.size() > 1)
            barriers += ',';
        barriers += quote(b);
    }
    barriers += ']';
    std::string phase, owner = "null";
    std::visit(
        [&](auto const& p) {
            using T = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<T, Idle>)
                phase = "idle";
            else {
                phase = std::is_same_v<T, Running> ? "running" : "finalizing";
                owner = lease_json(p.owner);
            }
        },
        view.phase);
    return join(
        '{', '}',
        {"\"phase\":" + quote(phase), "\"owner\":" + owner, "\"barriers\":" + barriers,
         "\"pending_users\":" + std::to_string(view.pending_users),
         view.other_work ? "\"other_work\":true" : "\"other_work\":false",
         "\"pending_owner_events\":" + std::to_string(view.pending_owner_events),
         view.owner_work_active ? "\"owner_work_active\":true" : "\"owner_work_active\":false",
         view.source_scan_pending ? "\"source_scan_pending\":true"
                                  : "\"source_scan_pending\":false",
         view.compaction_active ? "\"compaction_active\":true" : "\"compaction_active\":false",
         "\"control_hold\":" + (view.control_hold ? control_json(*view.control_hold) : "null"),
         "\"temporary_hold\":" +
             (view.temporary_hold ? control_json(*view.temporary_hold) : "null"),
         "\"admission_revision\":" + quote(std::to_string(view.admission_revision)),
         view.serving ? "\"serving\":true" : "\"serving\":false",
         "\"background_admission\":" + quote(name(view.admission(TurnKind::background)))});
}
std::string LiveSession::drain_json() {
    return state_->drain_json();
}
NoticeBatchValue LiveSession::drain_values() {
    return state_->drain_values();
}
bool LiveSession::complete(std::string const& attempt, std::string const& terminal) {
    try {
        return state_->complete(wire::decimal_id(attempt), terminal);
    } catch (std::invalid_argument const&) {
        return false;
    }
}
bool LiveSession::complete_effect_value(std::string const& attempt, EffectReceiptValue receipt) {
    std::uint64_t identity = 0;
    auto end = attempt.data() + attempt.size();
    auto parsed = std::from_chars(attempt.data(), end, identity);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !identity)
        return false;
    return state_->complete_effect_value(identity, std::move(receipt));
}
void LiveSession::request_stop() {
    state_->resident().request_stop();
}
std::string LiveSession::join_json() {
    return state_->joined();
}

bool LiveSession::transport_values_enabled() const noexcept {
    return http_enabled();
}
bool LiveSession::http_enabled() const noexcept {
#ifdef PAL_NATIVE_HTTP
    return true;
#else
    return false;
#endif
}
#ifdef PAL_NATIVE_HTTP
namespace {
using J = nlohmann::json;
std::string hex(std::string_view bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char c : bytes) {
        out.push_back(digits[c >> 4]);
        out.push_back(digits[c & 15]);
    }
    return out;
}
std::string unhex(std::string_view s) {
    if (s.size() % 2)
        throw std::invalid_argument("invalid byte encoding");
    auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        throw std::invalid_argument("invalid byte encoding");
    };
    std::string out;
    out.reserve(s.size() / 2);
    for (std::size_t i = 0; i < s.size(); i += 2)
        out.push_back(static_cast<char>(digit(s[i]) * 16 + digit(s[i + 1])));
    return out;
}
J http_failure(http::Failure const& f) {
    return {{"kind", "failure"},
            {"code", static_cast<int>(f.kind)},
            {"extent", static_cast<int>(f.extent)},
            {"transport_code", f.transport_code}};
}
J http_observation(http::Observation const& value) {
    return std::visit(
        [](auto const& v) -> J {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, http::Head>) {
                J headers = J::array();
                for (auto const& h : v.headers)
                    headers.push_back(J::array({h.name, hex(h.value)}));
                return {{"kind", "head"},
                        {"status", v.status},
                        {"headers", std::move(headers)},
                        {"framing", v.framing == http::ReceivedFraming::sse ? "sse" : "bytes"}};
            } else if constexpr (std::is_same_v<T, http::Chunk>)
                return {{"kind", "chunk"}, {"bytes", hex(v.bytes)}};
            else if constexpr (std::is_same_v<T, http::SseEvent>)
                return {{"kind", "sse"},
                        {"event", v.event},
                        {"id", v.id},
                        {"data_hex", hex(v.data)},
                        {"retry_ms", v.retry_ms ? J(*v.retry_ms) : J(nullptr)}};
            else if constexpr (std::is_same_v<T, http::Activity>)
                return {{"kind", "activity"}};
            else if constexpr (std::is_same_v<T, http::End>)
                return {{"kind", "end"}};
            else if constexpr (std::is_same_v<T, http::Cancelled>)
                return {{"kind", "cancelled"}};
            else
                return http_failure(v);
        },
        value);
}
}
std::string LiveSession::http_open_pool(bool direct, std::string const& ca) {
    auto& bridge = state_->http_bridge();
    if (!bridge.await_ready())
        throw std::runtime_error("HTTP service unavailable");
    auto p = bridge.open_pool(direct ? http::ProxyPolicy::direct : http::ProxyPolicy::environment,
                              ca.empty() ? std::nullopt : std::optional<std::string>(ca));
    if (!p)
        throw std::runtime_error("HTTP pool admission refused");
    try {
        return std::to_string(p->value);
    } catch (...) {
        (void)bridge.retire(*p);
        throw;
    }
}
std::string LiveSession::http_submit(std::string const& pool, std::string const& request) {
    auto j = J::parse(request);
    if (!j.is_object() || j.size() != 8)
        throw std::invalid_argument("invalid HTTP envelope");
    http::Request r;
    r.method = j.at("method").get<std::string>();
    r.url = j.at("url").get<std::string>();
    if (!j.at("headers").is_array())
        throw std::invalid_argument("invalid HTTP headers");
    for (auto const& h : j.at("headers")) {
        if (!h.is_array() || h.size() != 2)
            throw std::invalid_argument("invalid HTTP header");
        r.headers.push_back({h.at(0).get<std::string>(), unhex(h.at(1).get<std::string>())});
    }
    if (!j.at("body").is_null())
        r.body = unhex(j.at("body").get<std::string>());
    auto framing = j.at("framing").get<std::string>();
    if (framing == "auto_sse")
        r.framing = http::Framing::auto_sse;
    else if (framing != "bytes")
        throw std::invalid_argument("invalid HTTP framing");
    auto bounded_unsigned = [&](char const* name, std::uint64_t limit) {
        auto const& v = j.at(name);
        if (!v.is_number_unsigned())
            throw std::invalid_argument("invalid HTTP bound");
        auto n = v.get<std::uint64_t>();
        if (!n || n > limit)
            throw std::invalid_argument("invalid HTTP bound");
        return n;
    };
    r.timeout_ms = static_cast<std::uint32_t>(
        bounded_unsigned("timeout_ms", std::numeric_limits<std::uint32_t>::max()));
    r.max_response_bytes = static_cast<std::size_t>(
        bounded_unsigned("max_response_bytes", std::numeric_limits<std::size_t>::max()));
    r.max_event_bytes =
        static_cast<std::size_t>(bounded_unsigned("max_event_bytes", r.max_response_bytes));
    return http_submit_value(pool, std::move(r));
}
std::string LiveSession::http_submit_value(std::string const& pool, http::Request r) {
    auto& bridge = state_->http_bridge();
    auto a = bridge.submit(http::PoolId{wire::decimal_id(pool)}, std::move(r));
    if (auto* id = std::get_if<http::RequestId>(&a)) {
        // If marshaling the handle fails, the staged request was never
        // exposed. Withdraw and join it instead of leaking admission.
        try {
            return J{{"kind", "admitted"}, {"request", std::to_string(id->value)}}.dump();
        } catch (...) {
            (void)bridge.close_request(*id);
            throw;
        }
    }
    return http_failure(std::get<http::Failure>(a)).dump();
}
http::Observation LiveSession::http_next_value(std::string const& id) {
    return state_->http_bridge().next({wire::decimal_id(id)});
}
std::string LiveSession::http_next(std::string const& id) {
    return http_observation(http_next_value(id)).dump();
}
bool LiveSession::http_cancel(std::string const& id) {
    return state_->http_bridge().cancel({wire::decimal_id(id)});
}
bool LiveSession::http_close(std::string const& id) {
    return state_->http_bridge().close_request({wire::decimal_id(id)});
}
bool LiveSession::http_retire(std::string const& id) {
    return state_->http_bridge().retire({wire::decimal_id(id)});
}
namespace {
J ws_result(ws::Result const& result) {
    auto headers = [](auto const& items) {
        J out = J::array();
        for (auto const& h : items)
            out.push_back(J::array({h.name, hex(h.value)}));
        return out;
    };
    return std::visit(
        [&](auto const& v) -> J {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, ws::Opened>)
                return {{"kind", "opened"}, {"headers", headers(v.headers)}};
            else if constexpr (std::is_same_v<T, ws::Sent>)
                return {{"kind", "sent"}};
            else if constexpr (std::is_same_v<T, ws::Message>)
                return {{"kind", "message"},
                        {"text", v.kind == ws::MessageKind::text},
                        {"bytes", hex(v.bytes)}};
            else if constexpr (std::is_same_v<T, ws::Available>)
                return {{"kind", "available"}, {"open", v.open}};
            else if constexpr (std::is_same_v<T, ws::Closed>)
                return {{"kind", "closed"},
                        {"code", v.code ? J(*v.code) : J(nullptr)},
                        {"reason", v.reason}};
            else if constexpr (std::is_same_v<T, ws::Rejected>)
                return {{"kind", "rejected"},
                        {"status", v.status},
                        {"headers", headers(v.headers)},
                        {"body", hex(v.body)},
                        {"body_complete", v.body_complete}};
            else if constexpr (std::is_same_v<T, ws::Failure>)
                return {{"kind", "failure"},
                        {"code", static_cast<int>(v.kind)},
                        {"extent", static_cast<int>(v.extent)},
                        {"transport_code", v.transport_code}};
            else
                return {{"kind", "cancelled"}};
        },
        result);
}
std::uint64_t ws_bound(J const& j, char const* name, std::uint64_t limit) {
    auto const& v = j.at(name);
    if (!v.is_number_unsigned())
        throw std::invalid_argument("invalid WebSocket bound");
    auto n = v.get<std::uint64_t>();
    if (!n || n > limit)
        throw std::invalid_argument("invalid WebSocket bound");
    return n;
}
}
std::string LiveSession::ws_stage(std::string const& config) {
    auto j = J::parse(config);
    if (!j.is_object() || j.size() != 6)
        throw std::invalid_argument("invalid WebSocket config");
    ws::Connect c;
    c.url = j.at("url").get<std::string>();
    if (!j.at("headers").is_array())
        throw std::invalid_argument("invalid WebSocket headers");
    for (auto const& h : j.at("headers")) {
        if (!h.is_array() || h.size() != 2)
            throw std::invalid_argument("invalid WebSocket header");
        c.headers.push_back({h.at(0).get<std::string>(), unhex(h.at(1).get<std::string>())});
    }
    c.proxy =
        j.at("direct").get<bool>() ? http::ProxyPolicy::direct : http::ProxyPolicy::environment;
    if (!j.at("ca").is_null())
        c.ca_bundle = j.at("ca").get<std::string>();
    c.timeout_ms = static_cast<std::uint32_t>(
        ws_bound(j, "timeout_ms", std::numeric_limits<std::uint32_t>::max()));
    c.max_message_bytes = static_cast<std::size_t>(
        ws_bound(j, "max_message_bytes", std::numeric_limits<std::size_t>::max()));
    return ws_stage_value(std::move(c));
}
std::string LiveSession::ws_stage_value(ws::Connect c) {
    auto& bridge = state_->ws_bridge();
    if (!bridge.await_ready())
        throw std::runtime_error("WebSocket service unavailable");
    auto id = bridge.stage(std::move(c));
    if (!id)
        throw std::runtime_error("WebSocket admission refused");
    try {
        return std::to_string(id->value);
    } catch (...) {
        (void)bridge.close(*id);
        throw;
    }
}
std::string LiveSession::ws_perform(std::string const& identity, std::string const& operation) {
    auto j = J::parse(operation);
    if (!j.is_object())
        throw std::invalid_argument("invalid WebSocket operation");
    auto kind = j.at("kind").get<std::string>();
    ws::Action action;
    if (kind == "open" && j.size() == 1)
        action = ws::Open{};
    else if (kind == "probe" && j.size() == 1)
        action = ws::Probe{};
    else if (kind == "receive" && j.size() == 2)
        action = ws::Receive{static_cast<std::uint32_t>(
            ws_bound(j, "timeout_ms", std::numeric_limits<std::uint32_t>::max()))};
    else if (kind == "send" && j.size() == 4)
        action =
            ws::Send{{j.at("text").get<bool>() ? ws::MessageKind::text : ws::MessageKind::binary,
                      unhex(j.at("bytes").get<std::string>())},
                     static_cast<std::uint32_t>(
                         ws_bound(j, "timeout_ms", std::numeric_limits<std::uint32_t>::max()))};
    else
        throw std::invalid_argument("invalid WebSocket operation");
    return ws_result(ws_perform_value(identity, std::move(action))).dump();
}
ws::Result LiveSession::ws_perform_value(std::string const& identity, ws::Action action) {
    return state_->ws_bridge().perform({wire::decimal_id(identity)}, std::move(action));
}
bool LiveSession::ws_cancel(std::string const& id) {
    return state_->ws_bridge().cancel({wire::decimal_id(id)});
}
bool LiveSession::ws_close(std::string const& id) {
    return state_->ws_bridge().close({wire::decimal_id(id)});
}

#else
std::string LiveSession::http_submit_value(std::string const&, http::Request) {
    throw std::runtime_error("native HTTP disabled");
}
http::Observation LiveSession::http_next_value(std::string const&) {
    return http::Failure{http::FailureKind::unavailable, http::SubmissionExtent::not_connected};
}
std::string LiveSession::ws_stage_value(ws::Connect) {
    throw std::runtime_error("native WebSocket disabled");
}
ws::Result LiveSession::ws_perform_value(std::string const&, ws::Action) {
    return ws::Failure{http::FailureKind::unavailable, ws::Extent::not_connected};
}
std::string LiveSession::http_open_pool(bool, std::string const&) {
    throw std::runtime_error("native HTTP disabled");
}
std::string LiveSession::http_submit(std::string const&, std::string const&) {
    throw std::runtime_error("native HTTP disabled");
}
std::string LiveSession::http_next(std::string const&) {
    throw std::runtime_error("native HTTP disabled");
}
bool LiveSession::http_cancel(std::string const&) {
    return false;
}
bool LiveSession::http_close(std::string const&) {
    return false;
}
bool LiveSession::http_retire(std::string const&) {
    return false;
}
std::string LiveSession::ws_stage(std::string const&) {
    throw std::runtime_error("native WebSocket disabled");
}
std::string LiveSession::ws_perform(std::string const&, std::string const&) {
    throw std::runtime_error("native WebSocket disabled");
}
bool LiveSession::ws_cancel(std::string const&) {
    return false;
}
bool LiveSession::ws_close(std::string const&) {
    return false;
}

#endif

} // namespace pal::native_v1::live
