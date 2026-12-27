#pragma once
#include <array>
#include "lane_credits.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include <exception>
#define SM_DEF "reply_permit.inc"
#include <jacquard/atomic_machine.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <semaphore>
#include <type_traits>
#include <utility>
#if __has_include(<flux_foundry/utility/concurrent_queues.h>)
#include <flux_foundry/utility/concurrent_queues.h>
#include <flux_foundry/base/type_erase_base.h>
#else
#include <utility/concurrent_queues.h>
#include <base/type_erase_base.h>
#endif

namespace pal::native_v1::detail {

// A move-only, allocation-free result envelope. No RTTI, heap fallback, or
// reference to the concrete producer. The result type is checked at take.
// FF owns the placement, relocation and destruction of each inline value.
// The engaged bit and padding fit in one additional alignment unit. Verify
// the exact FF manager before consuming the slot; an empty value never matches.
template <std::size_t Bytes>
class ReplyValue final
    : private flux_foundry::raw_type_erase_base<
          ReplyValue<Bytes>, Bytes + alignof(std::max_align_t), alignof(std::max_align_t), void()> {
    using Base =
        flux_foundry::raw_type_erase_base<ReplyValue<Bytes>, Bytes + alignof(std::max_align_t),
                                          alignof(std::max_align_t), void()>;
    friend Base;
    static void stub() noexcept {}
    // Keep FF storage out of the conversion set of an open result (notably
    // JSON). Its ADL range probes must never see a flow storage base class.
    template <class R> struct Payload {
        R result;
        Payload(std::in_place_t, R input) noexcept : result(transfer::move(input)) {}
    };
    template <class T, bool Inline> void do_customize() noexcept {
        static_assert(Inline, "blocking replies must remain inline");
        this->manager_ = flux_foundry::life_span_manager<T, Inline>::manage;
    }

  public:
    template <class R> explicit ReplyValue(R value) noexcept {
        static_assert(sizeof(R) <= Bytes && alignof(R) <= alignof(std::max_align_t),
                      "reply exceeds inline owner slot");
        static_assert(std::is_nothrow_move_constructible_v<R> && std::is_nothrow_destructible_v<R>);
        this->template emplace<flux_foundry::inplace_t<Payload<R>>>(std::in_place,
                                                                    transfer::move(value));
    }
    ReplyValue(ReplyValue&&) noexcept = default;
    ReplyValue(ReplyValue const&) = delete;
    ReplyValue& operator=(ReplyValue const&) = delete;
    ReplyValue& operator=(ReplyValue&&) = delete;
    template <class R> R take() && noexcept {
        using Slot = flux_foundry::inplace_t<Payload<R>>;
        if (this->manager_ != flux_foundry::life_span_manager<Slot, true>::manage)
            std::terminate();
        auto result = flux_foundry::tr_ptr<Slot, true>(this->data_)->steal();
        this->clear();
        return transfer::move(result).result;
    }
};

// A lane owns the slots until its producer loop has joined. Each caller
// acquires a free credit, then the FF owner moves exactly one result through
// that slot's SPSC queue. Only the synchronous caller waits. Neither party
// has a pointer into the other party's stack or shared result ownership.
//
// The one-shot permit is a resource token (not a second business lifecycle):
// a successful CAS wins exclusive access to check the full incarnation.
// A late/duplicate callback cannot consume a reused slot's credit.
template <std::size_t Slots = 256, std::size_t Bytes = 2048> class BlockingReplies {
  public:
    struct Ticket {
        std::size_t slot;
        std::uint64_t incarnation;
        friend bool operator==(Ticket, Ticket) = default;
    };

  private:
    struct Stamped {
        std::uint64_t incarnation;
        ReplyValue<Bytes> value;
        template <class R>
        Stamped(std::uint64_t id, R result) noexcept
            : incarnation(id), value(transfer::move(result)) {}
    };
    struct Slot {
        jacquard::ReplyPermit::Machine permit;
        // Only the caller owning the free credit may update this counter.
        std::uint64_t next = 1;
        std::binary_semaphore ready{0};
        flux_foundry::spsc_queue<Stamped, 1> result;
    };
    std::unique_ptr<Slot[]> slots_;
    const std::size_t capacity_;
    flux_foundry::mpmc_queue<std::size_t, Slots> free_;
    LaneCredits<Slots> available_;

    // Return is performed on the blocking consumer, never the FF owner.
    void return_credit(std::size_t index) noexcept {
        if (!slots_[index].permit.Return())
            std::terminate();
        free_.wait_and_emplace(transfer::move(index));
        available_.release();
    }
    void consume(Ticket ticket) noexcept {
        if (ticket.slot >= capacity_ || !ticket.incarnation)
            std::terminate();
        if (!slots_[ticket.slot].permit.Consume() ||
            slots_[ticket.slot].next - 1 != ticket.incarnation)
            std::terminate();
    }

  public:
    explicit BlockingReplies(std::size_t capacity) noexcept
        : slots_(capacity <= Slots ? storage::try_array<Slot>(capacity) : nullptr),
          capacity_(slots_ ? capacity : 0), available_(capacity_) {
        for (std::size_t i = 0; i < capacity_; ++i)
            free_.wait_and_emplace(std::size_t(i));
    }
    BlockingReplies(BlockingReplies const&) = delete;
    BlockingReplies& operator=(BlockingReplies const&) = delete;
    ~BlockingReplies() {
        for (std::size_t i = 0; i < capacity_; ++i)
            if (slots_[i].permit.state() != jacquard::ReplyPermit::State::Free)
                std::terminate();
    }
    explicit operator bool() const noexcept {
        return bool(slots_);
    }

    [[nodiscard]] std::optional<Ticket> try_reserve() noexcept {
        // FF's try_pop can miss under contention even with free entries.
        // Reserve a real credit first; only the external caller may wait for
        // its already-admitted queue handoff, never the producer owner.
        if (!available_.acquire())
            return {};
        auto number = free_.wait_and_pop();
        auto* slot = &slots_[number];
        if (slot->next == std::numeric_limits<std::uint64_t>::max())
            return {}; // exhausted slot is never reused
        auto ticket = Ticket{number, slot->next++};
        if (!slot->permit.Reserve())
            std::terminate();
        return ticket;
    }
    void refuse(Ticket ticket) noexcept {
        consume(ticket);
        return_credit(ticket.slot);
    }
    template <class R> void complete(Ticket ticket, R value) noexcept {
        consume(ticket);
        auto* slot = &slots_[ticket.slot];
        if (!slot->result.try_emplace(ticket.incarnation, transfer::move(value)))
            std::terminate();
        // The semaphore and queue live with the lane, including after the
        // consumer wakes. No result, pointer, or receipt lifetime is shared.
        slot->ready.release();
    }
    template <class R> R take(Ticket ticket) noexcept {
        if (ticket.slot >= capacity_ || !ticket.incarnation)
            std::terminate();
        auto* slot = &slots_[ticket.slot];
        slot->ready.acquire();
        auto received = slot->result.try_pop();
        if (!received || received.get().incarnation != ticket.incarnation)
            std::terminate();
        auto result = received.steal().value.template take<R>();
        return_credit(ticket.slot);
        return result;
    }
};
}
