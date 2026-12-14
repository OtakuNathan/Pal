#pragma once
#include "pal_native/model_host_values.hpp"
#include "pal_native/model_types.hpp"
#include "../execution/owner_cell.hpp"
#if __has_include(<flux_foundry/utility/concurrent_queues.h>)
#include <flux_foundry/utility/concurrent_queues.h>
#else
#include <utility/concurrent_queues.h>
#endif
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <thread>
#include <unistd.h>
#define SM_DEF "observation_slot.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model {
struct PollSlotMachine final : jacquard::ModelObservationSlot::Machine<PollSlotMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, PollSlotMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(PollSlotMachine::validate_rulebook());
class PollSlot {
    PollSlotMachine phase_;
    PollTicket pending_{}, next_{1};

  public:
    bool closed() const noexcept {
        return phase_.state() == PollSlotMachine::State::Closed;
    }
    PollAdmission preview() const noexcept {
        if (phase_.state() == PollSlotMachine::State::Closed)
            return {{PollCode::unavailable}};
        if (phase_.state() != PollSlotMachine::State::Idle)
            return {{PollCode::busy}};
        if (!next_.value)
            return {{PollCode::overflow}};
        return {{}, next_};
    }
    bool admit(PollTicket ticket) noexcept {
        auto value = preview();
        if (!value.status || value.ticket != ticket ||
            !phase_.dispatch<PollSlotMachine::Event::Admit>())
            return false;
        pending_ = ticket;
        ++next_.value;
        return true;
    }
    PollStatus match(PollTicket ticket) const noexcept {
        if (phase_.state() == PollSlotMachine::State::Closed)
            return {PollCode::unavailable};
        return phase_.state() == PollSlotMachine::State::Pending && ticket == pending_
                   ? PollStatus{}
                   : PollStatus{PollCode::stale};
    }
    bool join(PollTicket ticket) noexcept {
        if (!match(ticket) || !phase_.dispatch<PollSlotMachine::Event::Join>())
            return false;
        pending_ = {};
        return true;
    }
    bool refuse(PollTicket ticket) noexcept {
        if (!match(ticket) || !phase_.dispatch<PollSlotMachine::Event::Refuse>())
            return false;
        pending_ = {};
        return true;
    }
    bool abandon_after_producer_join() noexcept {
        if (phase_.state() != PollSlotMachine::State::Pending) {
            if (!close())
                std::terminate();
            return false;
        }
        if (!phase_.dispatch<PollSlotMachine::Event::Abandon>())
            std::terminate();
        pending_ = {};
        return true;
    }
    PollStatus close() noexcept {
        if (phase_.state() == PollSlotMachine::State::Closed)
            return {};
        if (phase_.state() != PollSlotMachine::State::Idle)
            return {PollCode::busy};
        if (!phase_.dispatch<PollSlotMachine::Event::Close>())
            std::terminate();
        return {};
    }
};
class PollWake {
    int reader_ = -1, writer_ = -1;
    PollStatus status_{PollCode::unavailable};
    static void close_fd(int& fd) noexcept {
        if (fd >= 0)
            (void)::close(std::exchange(fd, -1));
    }

  public:
    PollWake() noexcept {
        int ends[2];
        if (::pipe(ends)) {
            status_ = {PollCode::io, errno};
            return;
        }
        reader_ = ends[0];
        writer_ = ends[1];
        for (auto fd : ends) {
            if (::fcntl(fd, F_SETFL, O_NONBLOCK) < 0 || ::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
                status_ = {PollCode::io, errno};
                return;
            }
        }
        status_ = {};
    }
    PollWake(PollWake const&) = delete;
    PollWake& operator=(PollWake const&) = delete;
    ~PollWake() {
        close_fd(reader_);
        close_fd(writer_);
    }
    PollStatus status() const noexcept {
        return status_;
    }
    int fd() const noexcept {
        return reader_;
    }
    // Sole FF producer. Publish the owning receipt before signalling.
    void notify() noexcept {
        char byte = 1;
        for (;;) {
            auto n = ::write(writer_, &byte, 1);
            if (n == 1)
                return;
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                return;
            close_fd(writer_); // reader sees EOF; exact receipt remains queued.
            return;
        }
    }
    // Sole consumer. Never pop a receipt before its notification, so a
    // callback which publishes early cannot leave a stale readiness signal.
    std::pair<PollStatus, bool> signal() noexcept {
        char byte = 0;
        for (;;) {
            auto n = ::read(reader_, &byte, 1);
            if (n == 1)
                return {{}, true};
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                return {{}, false};
            return {{PollCode::io, n == 0 ? EPIPE : errno}, true};
        }
    }
};
// One persistent bounded channel per opened stream. The consumer owns
// its storage; the producer receives only a ticketed completion port.
// Removing the public registry entry does not reclaim the channel until
// the producer has release-published its final access.
template <class Value> class AsyncChannel {
    struct Receipt {
        PollTicket ticket;
        Value value;
    };
    static_assert(std::is_nothrow_move_constructible_v<Receipt>);
    const std::thread::id owner_ = std::this_thread::get_id();
    execution::OwnerCell<PollSlot> slot_;
    PollWake wake_;
    flux_foundry::spsc_queue<Receipt, 1> receipts_;
    bool broken_ = false;
    std::uint64_t last_consumed_ = 0; // consumer only
    std::atomic<std::uint64_t> last_producer_join_{0};
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }

  public:
    class Producer {
        AsyncChannel* channel_; // stable SPSC port, retained by owner until exact join
        PollTicket ticket_;
        friend class AsyncChannel;
        Producer(AsyncChannel* channel, PollTicket ticket) noexcept
            : channel_(channel), ticket_(ticket) {}

      public:
        void complete(Value value) const noexcept {
            channel_->complete(ticket_, std::move(value));
        }
    };
    Producer producer(PollTicket ticket) noexcept {
        if (!on_owner() ||
            !slot_.read([ticket](PollSlot const& slot) { return bool(slot.match(ticket)); }))
            std::terminate();
        return Producer(this, ticket);
    }
    bool reclaimable() const noexcept {
        if (!on_owner())
            std::terminate();
        return slot_.read([](PollSlot const& slot) { return slot.closed(); }) &&
               last_producer_join_.load(std::memory_order_acquire) == last_consumed_;
    }
    PollOpened opened() const noexcept {
        return {wake_.status(), wake_.fd()};
    }
    PollAdmission preview() const noexcept {
        if (!on_owner())
            return {{PollCode::wrong_owner}};
        if (broken_)
            return {{PollCode::unavailable}};
        return slot_.read([](PollSlot const& slot) { return slot.preview(); });
    }
    bool admit(PollTicket ticket) noexcept {
        return on_owner() && slot_.write([ticket](PollSlot& slot) { return slot.admit(ticket); });
    }
    bool refuse(PollTicket ticket) noexcept {
        return on_owner() && slot_.write([ticket](PollSlot& slot) { return slot.refuse(ticket); });
    }
    void complete(PollTicket ticket, Value value) noexcept {
        if (ticket.value <= last_producer_join_.load(std::memory_order_relaxed))
            std::terminate();
        if (!receipts_.try_emplace(Receipt{ticket, std::move(value)}))
            std::terminate();
        wake_.notify();
        // The consumer may already have taken the receipt and closed its
        // public handle. This is the final channel access by the producer.
        last_producer_join_.store(ticket.value, std::memory_order_release);
    }
    struct Taken {
        PollStatus status{};
        std::optional<Value> value{};
    };
    // A reusable operation slot cannot be reissued until both sides have
    // joined the prior receipt, even if the consumer observed readiness first.
    bool reusable() const noexcept {
        if (!on_owner())
            return false;
        return !broken_ && last_producer_join_.load(std::memory_order_acquire) == last_consumed_ &&
               bool(slot_.read([](PollSlot const& slot) { return slot.preview(); }).status);
    }
    bool pending_receipt() const noexcept {
        if (!on_owner())
            std::terminate();
        return last_producer_join_.load(std::memory_order_acquire) != last_consumed_ ||
               slot_.read([](PollSlot const& slot) {
                   return slot.preview().status.code == PollCode::busy;
               });
    }
    Taken take_value(PollTicket ticket) noexcept {
        if (!on_owner())
            return {{PollCode::wrong_owner}};
        auto matched = slot_.read([ticket](PollSlot const& slot) { return slot.match(ticket); });
        if (!matched)
            return {matched};
        auto [transport, ready] = wake_.signal();
        if (!transport)
            broken_ = true;
        if (!ready)
            return {};
        auto result = receipts_.try_pop();
        if (!result) {
            if (transport)
                std::terminate();
            result.emplace(receipts_.wait_and_pop());
        }
        auto value = result.steal();
        if (value.ticket != ticket ||
            !slot_.write([ticket](PollSlot& slot) { return slot.join(ticket); }))
            std::terminate();
        last_consumed_ = ticket.value;
        return {transport, std::move(value.value)};
    }
    PollRetire after_producer_join() noexcept {
        if (!on_owner())
            std::terminate();
        auto abandoned =
            slot_.write([](PollSlot& slot) { return slot.abandon_after_producer_join(); });
        // The producer thread has joined. The detached observation can no
        // longer be resumed and is disposed as lost-consumer, not successful take.
        if (!abandoned)
            return PollRetire::closed;
        return receipts_.try_pop() ? PollRetire::abandoned : PollRetire::unresolved;
    }
    PollStatus close() noexcept {
        if (!on_owner())
            return {PollCode::wrong_owner};
        return slot_.write([](PollSlot& slot) { return slot.close(); });
    }
};
// The existing per-stream Python-facing observation adapter uses exactly
// the same generated slot, wake and bounded receipt transport.
class AsyncObservation final : public AsyncChannel<Observed> {
  public:
    PollTaken take(PollTicket ticket) noexcept {
        return take_observed(ticket).raw();
    }
    ObservedPoll take_observed(PollTicket ticket) noexcept {
        auto result = take_value(ticket);
        return {result.status, std::move(result.value)};
    }
};
}
