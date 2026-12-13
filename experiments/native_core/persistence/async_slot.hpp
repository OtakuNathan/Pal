#pragma once
#include "journal.hpp"
#include "../execution/owner_cell.hpp"
#if __has_include(<flux_foundry/utility/concurrent_queues.h>)
#include <flux_foundry/utility/concurrent_queues.h>
#else
#include <utility/concurrent_queues.h>
#endif
#include <thread>
#define SM_DEF "journal_slot.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::persistence {
struct JournalNumber {
    std::uint64_t value = 0;
    bool operator==(JournalNumber const&) const = default;
};
struct Admission {
    Failure failure{};
    JournalNumber ticket{};
};
template <class Value> struct TypedTaken {
    Failure transport{};
    bool ready = false;
    Value reply{};
};
using Taken = TypedTaken<Reply>;
struct SlotMachine final : jacquard::ResidentJournalSlot::Machine<SlotMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, SlotMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(SlotMachine::validate_rulebook());
class Slot {
    SlotMachine phase_;
    JournalNumber pending_{}, next_{1};

  public:
    Admission preview() const noexcept {
        if (phase_.state() == SlotMachine::State::Closed)
            return {{Code::unavailable}};
        if (phase_.state() != SlotMachine::State::Idle)
            return {{Code::busy}};
        if (!next_.value)
            return {{Code::overflow}};
        return {{}, next_};
    }
    bool admit(JournalNumber ticket) noexcept {
        auto next = preview();
        if (!next.failure.ok() || ticket != next.ticket ||
            !phase_.dispatch<SlotMachine::Event::Admit>())
            return false;
        pending_ = ticket;
        ++next_.value;
        return true;
    }
    Failure match(JournalNumber ticket) const noexcept {
        if (phase_.state() == SlotMachine::State::Closed)
            return {Code::unavailable};
        return phase_.state() == SlotMachine::State::Running && ticket == pending_
                   ? Failure{}
                   : Failure{Code::stale};
    }
    bool join(JournalNumber ticket) noexcept {
        if (!match(ticket).ok() || !phase_.dispatch<SlotMachine::Event::Join>())
            return false;
        pending_ = {};
        return true;
    }
    Failure can_close() const noexcept {
        return phase_.state() == SlotMachine::State::Running ? Failure{Code::busy} : Failure{};
    }
    Failure close() noexcept {
        if (phase_.state() == SlotMachine::State::Closed)
            return {};
        if (phase_.state() != SlotMachine::State::Idle)
            return {Code::busy};
        return phase_.dispatch<SlotMachine::Event::Close>() ? Failure{} : Failure{Code::invalid};
    }
    // Destruction is an explicit lost-consumer disposition after the producer
    // has joined; a normal caller must take its exact completion first.
    bool abandon_after_join() noexcept {
        if (phase_.state() != SlotMachine::State::Running)
            return close().ok();
        pending_ = {};
        return phase_.dispatch<SlotMachine::Event::Abandon>();
    }
};
class Wake {
    Descriptor reader_, writer_;
    Failure init_{Code::unavailable};

  public:
    Wake() noexcept {
        int ends[2];
        if (::pipe(ends) != 0) {
            init_ = io_failure();
            return;
        }
        reader_ = Descriptor(ends[0]);
        writer_ = Descriptor(ends[1]);
        for (int fd : ends) {
            if (::fcntl(fd, F_SETFL, O_NONBLOCK) < 0 || ::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
                init_ = io_failure();
                return;
            }
        }
        init_ = {};
    }
    [[nodiscard]] Failure status() const noexcept {
        return init_;
    }
    [[nodiscard]] int fd() const noexcept {
        return reader_.get();
    }
    // Only the storage producer writes. A permanently failed wake closes the
    // write end after publishing the receipt, making EOF readable. Physical
    // commit evidence still reaches the consumer.
    void notify() noexcept {
        char byte = 1;
        for (;;) {
            auto n = ::write(writer_.get(), &byte, 1);
            if (n == 1)
                return;
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                return;
            (void)writer_.close();
            return;
        }
    }
    // The consumer must observe a notification before it pops. A producer may
    // have pushed a completed value but not yet signalled; taking it early
    // would leave a stale byte for the next admission.
    Outcome<bool> signal() noexcept {
        char byte = 0;
        for (;;) {
            auto n = ::read(reader_.get(), &byte, 1);
            if (n == 1)
                return {{}, true};
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                return {{}, false};
            return {io_failure(n == 0 ? EPIPE : errno), true};
        }
    }
};
template <class Value> class TypedAsyncTransport {
    struct Complete {
        JournalNumber ticket;
        Value reply;
    };
    static_assert(std::is_nothrow_move_constructible_v<Complete>);
    const std::thread::id owner_ = std::this_thread::get_id();
    execution::OwnerCell<Slot> slot_;
    Wake wake_;
    flux_foundry::spsc_queue<Complete, 1> receipts_;
    bool wake_broken_ = false; // consumer only
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }

  public:
    Failure status() const noexcept {
        return wake_.status();
    }
    int fd() const noexcept {
        return wake_.fd();
    }
    Admission preview() const noexcept {
        if (!on_owner() || wake_broken_)
            return {{Code::unavailable}};
        return slot_.read([](Slot const& slot) { return slot.preview(); });
    }
    bool admit(JournalNumber ticket) noexcept {
        return on_owner() && slot_.write([ticket](Slot& slot) { return slot.admit(ticket); });
    }
    // The FF producer owns the completion value until the bounded queue
    // accepts it. Neither producer nor queue borrows any owner Lease.
    void complete(JournalNumber ticket, Value reply) noexcept {
        if (!receipts_.try_emplace(Complete{ticket, std::move(reply)})) {
            std::fputs("native journal completion credit violated\n", stderr);
            std::terminate();
        }
        wake_.notify();
    }
    TypedTaken<Value> take(JournalNumber ticket) noexcept {
        if (!on_owner())
            return {{Code::unavailable}};
        auto match = slot_.read([ticket](Slot const& slot) { return slot.match(ticket); });
        if (!match.ok())
            return {match};
        auto signal = wake_.signal();
        if (!signal.failure.ok())
            wake_broken_ = true;
        if (!signal.value)
            return {};
        // EOF on a broken writer follows publication. Waiting on a broken read
        // descriptor is only a cold transport-failure join, never a silent loss
        // of the physical write result.
        auto receipt = receipts_.try_pop();
        if (!receipt) {
            if (signal.failure.ok()) {
                std::fputs("native journal wake without completion\n", stderr);
                std::terminate();
            }
            receipt.emplace(receipts_.wait_and_pop());
        }
        auto owned = receipt.steal();
        if (owned.ticket != ticket ||
            !slot_.write([ticket](Slot& slot) { return slot.join(ticket); })) {
            std::fputs("native journal completion ticket invariant violated\n", stderr);
            std::terminate();
        }
        return {signal.failure, true, std::move(owned.reply)};
    }
    Failure can_close() const noexcept {
        if (!on_owner())
            return {Code::unavailable};
        return slot_.read([](Slot const& slot) { return slot.can_close(); });
    }
    Failure close() noexcept {
        if (!on_owner())
            return {Code::unavailable};
        return slot_.write([](Slot& slot) { return slot.close(); });
    }
    void after_producer_join() noexcept {
        if (!on_owner()) {
            std::fputs("native journal async owner destroyed off owner thread\n", stderr);
            return;
        }
        auto closing = close();
        if (closing.code == Code::busy) {
            std::fputs("native journal completion abandoned after producer join\n", stderr);
            if (!slot_.write([](Slot& slot) { return slot.abandon_after_join(); }))
                std::terminate();
        }
    }
};
using AsyncTransport = TypedAsyncTransport<Reply>;
}
