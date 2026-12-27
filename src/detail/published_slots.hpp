#pragma once
#include "../include/pal_native/transfer.hpp"
#include "notification.hpp"
#include <lease/lease.hpp>
#include <memory>
#include <optional>
#include <ranges>
#include <type_traits>
#include <utility>
#include "publication_slot.hpp"

namespace pal::native_v1::detail {
// One serial writer owns an append-only chain. A link is published once and
// never revoked. Only the writer mutates the contents of an inactive slot.
// Readers claim the published slot, then borrow the stable value. A writer
// retires a slot without waiting for readers that still hold its old value.
template <class T> class PublishedSlots {
    using Protocol = jacquard::PublicationSlot;
    struct Slot {
        std::optional<T> value;
        lease::access::exclusive_access<std::optional<T>, lease::access::shared> authority;
        Protocol::Machine phase;
        std::unique_ptr<Slot> next;
        Notification linked;
        explicit Slot(T initial)
            : value(std::in_place, transfer::move(initial)),
              authority(lease::access::make_rw<lease::access::shared>(value)) {}
    };
    struct ReadGuard {
        Slot* slot;
        ~ReadGuard() noexcept {
            if (!slot->phase.ReturnLive() && !slot->phase.ReturnOld())
                std::terminate();
        }
    };
    std::unique_ptr<Slot> first_;
    Notification ready_;
    std::size_t count_ = 0;

  public:
    PublishedSlots() = default;
    PublishedSlots(PublishedSlots const&) = delete;
    PublishedSlots& operator=(PublishedSlots const&) = delete;
    ~PublishedSlots() {
        while (first_) {
            if (first_->phase.payload())
                std::terminate();
            auto next = std::exchange(first_->next, nullptr);
            first_.reset(next.release());
        }
    }
    void publish(T value) {
        Slot* previous = nullptr;
        Slot* chosen = nullptr;
        Slot* last = nullptr;
        for (auto* slot = first_.get(); slot; slot = slot->next.get()) {
            if (slot->phase.state() == Protocol::State::Published)
                previous = slot;
            else if (!chosen && slot->phase.Reuse())
                chosen = slot;
            if (previous && chosen)
                break;
            last = slot;
        }
        if (chosen)
            chosen->authority->emplace(transfer::move(value));
        else {
            auto created = std::make_unique<Slot>(transfer::move(value));
            if (last) {
                last->next.reset(created.release());
                chosen = last->next.get();
                last->linked.notify();
            } else {
                first_.reset(created.release());
                chosen = first_.get();
            }
            ++count_;
        }
        // Both CAS operations are no-fail owner operations. A reader arriving
        // during this gap retries without observing a torn or absent value.
        if (previous && !previous->phase.Retire())
            std::terminate();
        if (!chosen->phase.Open())
            std::terminate();
        if (!previous)
            ready_.notify();
    }
    template <class F, class R> R read(F fn, R empty) const {
        using Access = decltype(std::declval<Slot>().authority.borrow_ro());
        static_assert(std::is_same_v<R, std::invoke_result_t<F, Access>>);
        static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R> &&
                      !std::ranges::borrowed_range<R> && !std::is_same_v<R, Access>);
        if (!ready_.sent())
            return empty;
        for (;;) {
            for (auto* slot = first_.get(); slot;
                 slot = slot->linked.sent() ? slot->next.get() : nullptr) {
                if (!slot->phase.Read())
                    continue;
                ReadGuard guard{slot};
                return fn(slot->authority.borrow_ro());
            }
        }
    }
    std::size_t storage_count() const noexcept {
        return count_;
    }
};
}
