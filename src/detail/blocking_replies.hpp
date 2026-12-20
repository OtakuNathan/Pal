#pragma once
#include <array>
#include <atomic>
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
#else
#include <utility/concurrent_queues.h>
#endif

namespace pal::native_v1::detail {

// A move-only, allocation-free result envelope. No RTTI, heap fallback, or
// reference to the concrete producer. The result type is checked at take.
template <std::size_t Bytes> class ReplyValue {
    alignas(std::max_align_t) std::byte bytes_[Bytes];
    using Move = void (*)(void*, void*) noexcept;
    using Destroy = void (*)(void*) noexcept;
    Move move_ = nullptr;
    Destroy destroy_ = nullptr;
    void const* type_ = nullptr;
    template <class T> static inline constexpr int identity = 0;
    template <class T> static T* object(void* bytes) noexcept {
        return std::launder(reinterpret_cast<T*>(bytes));
    }
    void reset() noexcept {
        if (destroy_)
            destroy_(bytes_);
        move_ = nullptr;
        destroy_ = nullptr;
        type_ = nullptr;
    }

  public:
    template <class R> explicit ReplyValue(R value) noexcept {
        static_assert(sizeof(R) <= Bytes && alignof(R) <= alignof(std::max_align_t),
                      "reply exceeds inline owner slot");
        static_assert(std::is_nothrow_move_constructible_v<R> && std::is_nothrow_destructible_v<R>);
        ::new (static_cast<void*>(bytes_)) R(std::move(value));
        move_ = [](void* destination, void* source) noexcept {
            ::new (destination) R(std::move(*object<R>(source)));
            std::destroy_at(object<R>(source));
        };
        destroy_ = [](void* value) noexcept { std::destroy_at(object<R>(value)); };
        type_ = &identity<R>;
    }
    ReplyValue(ReplyValue&& other) noexcept
        : move_(std::exchange(other.move_, nullptr)),
          destroy_(std::exchange(other.destroy_, nullptr)),
          type_(std::exchange(other.type_, nullptr)) {
        if (move_)
            move_(bytes_, other.bytes_);
    }
    ReplyValue(ReplyValue const&) = delete;
    ReplyValue& operator=(ReplyValue const&) = delete;
    ReplyValue& operator=(ReplyValue&&) = delete;
    ~ReplyValue() {
        reset();
    }
    template <class R> R take() && noexcept {
        if (type_ != &identity<R>)
            std::terminate();
        auto result = std::move(*object<R>(bytes_));
        reset();
        return result;
    }
};

// A lane owns the slots until its producer loop has joined. Each caller
// acquires a free credit, then the FF owner moves exactly one result through
// that slot's SPSC queue. Only the synchronous caller waits. Neither party
// has a pointer into the other party's stack or shared result ownership.
//
// The one-shot permit is a resource token (not a second business lifecycle):
// successful CAS consumes the exact incarnation before queue publication.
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
        Stamped(std::uint64_t id, R result) noexcept : incarnation(id), value(std::move(result)) {}
    };
    struct Slot {
        std::atomic<std::uint64_t> permit{0};
        // Only the caller owning the free credit may update this counter.
        std::uint64_t next = 1;
        std::binary_semaphore ready{0};
        flux_foundry::spsc_queue<Stamped, 1> result;
    };
    std::unique_ptr<Slot[]> slots_;
    const std::size_t capacity_;
    flux_foundry::mpmc_queue<std::size_t, Slots> free_;
    std::atomic<std::size_t> outstanding_{0};
    std::atomic<std::size_t> available_{0};

    // Return is performed on the blocking consumer, never the FF owner.
    void return_credit(std::size_t index) noexcept {
        outstanding_.fetch_sub(1, std::memory_order_release);
        free_.wait_and_emplace(std::move(index));
        available_.fetch_add(1, std::memory_order_release);
    }
    void consume(Ticket ticket) noexcept {
        if (ticket.slot >= capacity_ || !ticket.incarnation)
            std::terminate();
        auto expected = ticket.incarnation;
        if (!slots_[ticket.slot].permit.compare_exchange_strong(expected, 0,
                                                                std::memory_order_acq_rel))
            std::terminate();
    }

  public:
    explicit BlockingReplies(std::size_t capacity) noexcept
        : slots_(capacity && capacity <= Slots ? new(std::nothrow) Slot[capacity] : nullptr),
          capacity_(slots_ ? capacity : 0) {
        for (std::size_t i = 0; i < capacity_; ++i)
            free_.wait_and_emplace(std::size_t(i));
        available_.store(capacity_, std::memory_order_relaxed);
    }
    BlockingReplies(BlockingReplies const&) = delete;
    BlockingReplies& operator=(BlockingReplies const&) = delete;
    ~BlockingReplies() {
        if (outstanding_.load(std::memory_order_acquire))
            std::terminate();
    }
    explicit operator bool() const noexcept {
        return bool(slots_);
    }

    [[nodiscard]] std::optional<Ticket> try_reserve() noexcept {
        // FF's try_pop can miss under contention even with free entries.
        // Reserve a real credit first; only the external caller may wait for
        // its already-admitted queue handoff, never the producer owner.
        auto available = available_.load(std::memory_order_acquire);
        while (available && !available_.compare_exchange_weak(available, available - 1,
                                                              std::memory_order_acq_rel)) {
        }
        if (!available)
            return {};
        auto number = free_.wait_and_pop();
        auto& slot = slots_[number];
        if (slot.next == std::numeric_limits<std::uint64_t>::max())
            return {}; // exhausted slot is never reused
        if (slot.permit.load(std::memory_order_relaxed))
            std::terminate();
        auto ticket = Ticket{number, slot.next++};
        outstanding_.fetch_add(1, std::memory_order_relaxed);
        slot.permit.store(ticket.incarnation, std::memory_order_release);
        return ticket;
    }
    void refuse(Ticket ticket) noexcept {
        consume(ticket);
        return_credit(ticket.slot);
    }
    template <class R> void complete(Ticket ticket, R value) noexcept {
        consume(ticket);
        auto& slot = slots_[ticket.slot];
        if (!slot.result.try_emplace(ticket.incarnation, std::move(value)))
            std::terminate();
        // The semaphore and queue live with the lane, including after the
        // consumer wakes. No result, pointer, or receipt lifetime is shared.
        slot.ready.release();
    }
    template <class R> R take(Ticket ticket) noexcept {
        if (ticket.slot >= capacity_ || !ticket.incarnation)
            std::terminate();
        auto& slot = slots_[ticket.slot];
        slot.ready.acquire();
        auto received = slot.result.try_pop();
        if (!received || received.get().incarnation != ticket.incarnation)
            std::terminate();
        auto result = std::move(received.get().value).template take<R>();
        return_credit(ticket.slot);
        return result;
    }
};
}
