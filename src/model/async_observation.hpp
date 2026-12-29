#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include <utility>
#include "pal_native/model_host_values.hpp"
#include "pal_native/model_types.hpp"
#include <lease/lease.hpp>
#if __has_include(<flux_foundry/utility/concurrent_queues.h>)
#include <flux_foundry/utility/concurrent_queues.h>
#else
#include <utility/concurrent_queues.h>
#endif
#include "../detail/lane_credits.hpp"
#include <cerrno>
#include <fcntl.h>
#include "pal_native/thread_affinity.hpp"
#include <unistd.h>
#define SM_DEF "observation_slot.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model {
struct PollSlotMachine final : jacquard::ModelObservationSlot::Machine<PollSlotMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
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
        pending_.value = ticket.value;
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
        pending_.value = 0;
        return true;
    }
    bool refuse(PollTicket ticket) noexcept {
        if (!match(ticket) || !phase_.dispatch<PollSlotMachine::Event::Refuse>())
            return false;
        pending_.value = 0;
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
        pending_.value = 0;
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
    static void close_fd(int* fd) noexcept {
        if (*fd >= 0)
            (void)::close(std::exchange(*fd, -1));
    }

  public:
    PollWake() noexcept {
        int ends[2];
        if (::pipe(ends)) {
            status_.code = PollCode::io;
            status_.system = errno;
            return;
        }
        reader_ = ends[0];
        writer_ = ends[1];
        for (auto fd : ends) {
            if (!posix::set_nonblocking(fd) || !posix::close_on_exec(fd)) {
                status_.code = PollCode::io;
                status_.system = errno;
                return;
            }
        }
        status_.code = PollCode::ok;
        status_.system = 0;
    }
    PollWake(PollWake const&) = delete;
    PollWake& operator=(PollWake const&) = delete;
    ~PollWake() {
        close_fd(&reader_);
        close_fd(&writer_);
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
            close_fd(&writer_); // reader sees EOF; exact receipt remains queued.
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
    ThreadAffinity owner_;
    PollSlot slot_value_;
    lease::access::exclusive_access<PollSlot> slot_ = lease::access::make_rw(slot_value_);
    // The owner controls every ticket. A producer can only publish its own
    // receipt. The pin keeps the transport alive across the final notify,
    // even if the consumer immediately removes the public observation.
    struct Mailbox {
        PollWake wake;
        flux_foundry::spsc_queue<Receipt, 1> receipts;
        // One pending receipt, plus the tail of the preceding wake. The
        // single FF producer always returns the earlier credit first.
        ::pal::native_v1::detail::LaneCredits<2> producers;
        std::uint64_t last_published = 0; // sole producer
        void complete(PollTicket ticket, Value value) noexcept {
            if (ticket.value <= last_published)
                std::terminate();
            if (!receipts.try_emplace(Receipt{ticket, transfer::move(value)}))
                std::terminate();
            last_published = ticket.value;
            wake.notify();
            producers.release();
        }
    };
    using Port = flux_foundry::lite_ptr<Mailbox>;
    Port port_{flux_foundry::in_place};
    bool broken_ = false;
    bool on_owner() const noexcept {
        return owner_.here();
    }

  public:
    class Producer {
        Port port_;
        PollTicket ticket_;
        friend class AsyncChannel;
        Producer(Port port, PollTicket ticket) noexcept
            : port_(transfer::move(port)), ticket_(ticket) {}

      public:
        void complete(Value value) const noexcept {
            port_->complete(ticket_, transfer::move(value));
        }
    };
    Producer producer(PollTicket ticket) noexcept {
        if (!on_owner() || !slot_.borrow_ro()->match(ticket))
            std::terminate();
        return Producer(port_, ticket);
    }
    bool reclaimable() const noexcept {
        if (!on_owner())
            std::terminate();
        return slot_.borrow_ro()->closed() && (!port_ || port_->producers.idle());
    }
    PollOpened opened() const noexcept {
        if (!port_)
            return {{PollCode::unavailable}, -1};
        return {port_->wake.status(), port_->wake.fd()};
    }
    PollAdmission preview() const noexcept {
        if (!on_owner())
            return {{PollCode::wrong_owner}};
        if (!port_ || broken_)
            return {{PollCode::unavailable}};
        return slot_.borrow_ro()->preview();
    }
    bool admit(PollTicket ticket) noexcept {
        if (!on_owner() || !port_ || !slot_->admit(ticket))
            return false;
        if (!port_->producers.acquire())
            std::terminate();
        return true;
    }
    bool refuse(PollTicket ticket) noexcept {
        if (!on_owner() || !slot_->refuse(ticket))
            return false;
        port_->producers.release();
        return true;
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
        return port_ && !broken_ && port_->producers.idle() &&
               bool(slot_.borrow_ro()->preview().status);
    }
    bool pending_receipt() const noexcept {
        if (!on_owner())
            std::terminate();
        return (port_ && !port_->producers.idle()) ||
               slot_.borrow_ro()->preview().status.code == PollCode::busy;
    }
    Taken take_value(PollTicket ticket) noexcept {
        if (!on_owner())
            return {{PollCode::wrong_owner}};
        auto matched = slot_.borrow_ro()->match(ticket);
        if (!matched)
            return {matched};
        auto [transport, ready] = port_->wake.signal();
        if (!transport)
            broken_ = true;
        if (!ready)
            return {};
        auto result = port_->receipts.try_pop();
        if (!result) {
            if (transport)
                std::terminate();
            result.emplace(port_->receipts.wait_and_pop());
        }
        auto value = result.steal();
        if (value.ticket != ticket || !slot_->join(ticket))
            std::terminate();
        return {transport, transfer::move(value).value};
    }
    PollRetire after_producer_join() noexcept {
        if (!on_owner())
            std::terminate();
        auto abandoned = slot_->abandon_after_producer_join();
        // The producer thread has joined. The detached observation can no
        // longer be resumed and is disposed as lost-consumer, not successful take.
        if (!abandoned)
            return PollRetire::closed;
        return port_->receipts.try_pop() ? PollRetire::abandoned : PollRetire::unresolved;
    }
    PollStatus close() noexcept {
        if (!on_owner())
            return {PollCode::wrong_owner};
        return slot_->close();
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
        return {result.status, std::exchange(result.value, {})};
    }
};
}
