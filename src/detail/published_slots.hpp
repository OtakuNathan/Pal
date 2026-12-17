#pragma once
#include <atomic>
#include <limits>
#include <memory>
#include <ranges>
#include <type_traits>
#include <utility>
#include <vector>
#include <lease/lease.hpp>

namespace pal::native_v1::detail {
// One writer owns the complete inventory. Readers only borrow a coherent
// immutable publication, then return an owning DTO. Slot addresses remain
// stable until the joined owner is destroyed. The writer never waits for
// a reader, never rewrites the current slot, and reuses an inactive slot
// only after all its read participants have left.
template <class T> class PublishedSlots {
    static constexpr std::size_t writing = std::size_t{1}
                                           << (std::numeric_limits<std::size_t>::digits - 1);
    static_assert(std::atomic<std::size_t>::is_always_lock_free);
    struct Slot {
        T value;
        lease::access::exclusive_access<T, lease::access::shared> authority;
        std::atomic<std::size_t> claims{writing};
        explicit Slot(T initial)
            : value(std::move(initial)),
              authority(lease::access::make_rw<lease::access::shared>(value)) {}
        bool claim_read() noexcept {
            auto prior = claims.load(std::memory_order_acquire);
            while (!(prior & writing) && prior != writing - 1) {
                if (claims.compare_exchange_weak(prior, prior + 1, std::memory_order_acq_rel,
                                                 std::memory_order_acquire))
                    return true;
            }
            return false;
        }
        void release_read() noexcept {
            auto prior = claims.fetch_sub(1, std::memory_order_release);
            if (!prior || (prior & writing))
                std::terminate();
        }
        bool claim_write() noexcept {
            std::size_t expected = 0;
            return claims.compare_exchange_strong(expected, writing, std::memory_order_acq_rel);
        }
        void replace(T next) {
            authority.write(
                [next = std::move(next)](T& value) mutable { value = std::move(next); });
        }
        void open() noexcept {
            if (claims.load(std::memory_order_relaxed) != writing)
                std::terminate();
            claims.store(0, std::memory_order_release);
        }
    };
    struct ReadGuard {
        Slot* slot;
        ~ReadGuard() {
            slot->release_read();
        }
    };
    static_assert(std::atomic<Slot*>::is_always_lock_free);
    std::atomic<Slot*> active_{nullptr};
    // Only the FF owner touches this inventory. Do not reclaim individual
    // slot addresses until all calling threads have joined the owner.
    std::vector<std::unique_ptr<Slot>> owned_;

  public:
    PublishedSlots() = default;
    PublishedSlots(PublishedSlots const&) = delete;
    PublishedSlots& operator=(PublishedSlots const&) = delete;
    ~PublishedSlots() {
        for (auto const& slot : owned_)
            if (slot->claims.load(std::memory_order_acquire))
                std::terminate();
    }
    // Owner only. Steady state reuses the same two slots, or the additional
    // slots materialized when independent readers pin previous versions.
    void publish(T value) {
        auto* previous = active_.load(std::memory_order_relaxed);
        Slot* chosen = nullptr;
        for (auto const& slot : owned_) {
            if (slot.get() != previous && slot->claim_write()) {
                chosen = slot.get();
                break;
            }
        }
        if (chosen)
            chosen->replace(std::move(value));
        else {
            auto created = std::make_unique<Slot>(std::move(value));
            chosen = created.get();
            owned_.push_back(std::move(created));
        }
        // A stale reader may have loaded this slot address before reuse.
        // It cannot read the new value until the new publication is visible.
        active_.store(chosen, std::memory_order_release);
        chosen->open();
    }
    template <class F, class R> R read(F fn, R empty) const {
        static_assert(std::is_same_v<R, std::invoke_result_t<F, T const&>>);
        static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R> &&
                      !std::ranges::borrowed_range<R>);
        for (;;) {
            auto* slot = active_.load(std::memory_order_acquire);
            if (!slot)
                return empty;
            if (!slot->claim_read())
                continue;
            ReadGuard guard{slot};
            if (slot != active_.load(std::memory_order_acquire))
                continue;
            // Destroy the read Lease before the slot credit is returned.
            auto access = slot->authority.borrow_ro();
            return access.read(std::move(fn));
        }
    }
    // Diagnostic, called by the writer only.
    std::size_t storage_count() const noexcept {
        return owned_.size();
    }
};
}
