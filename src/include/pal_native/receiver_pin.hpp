#pragma once
#include "pal_native/storage/owner.hpp"
#include "pal_native/transfer.hpp"
#include <concepts>
#include <exception>
#include <memory>
#include <type_traits>
#include <utility>

namespace pal::native_v1::transport_detail {
template <class Output> struct Receiver {
    // Address tag only. A pin always releases the exact concrete type.
  protected:
    ~Receiver() = default;
};

// Admission consumes one delivery right. An FF frame already has its own
// lifetime protocol. A plain callback instead transfers its sole owner.
// Rejection, cancellation and completed delivery each consume the same pin.
template <class Output> class ReceiverPin {
    using Sink = Receiver<Output>;
    struct Operations {
        void (*resume)(Sink*, Output) noexcept;
        void (*release)(Sink*) noexcept;
    };
    template <class T, bool Intrusive>
    static constexpr Operations ops{
        [](Sink* target, Output value) noexcept {
            static_assert(noexcept(static_cast<T*>(target)->resume(transfer::move(value))));
            static_cast<T*>(target)->resume(transfer::move(value));
        },
        [](Sink* target) noexcept {
            if constexpr (Intrusive)
                static_cast<T*>(target)->release();
            else {
                std::unique_ptr<T> retiring(static_cast<T*>(target));
            }
        }};
    Sink* target_{};
    Operations const* operations_{};
    ReceiverPin(Sink* target, Operations const* operations) noexcept
        : target_(target), operations_(operations) {}

  public:
    ReceiverPin() noexcept = default;
    ReceiverPin(ReceiverPin const&) = delete;
    ReceiverPin& operator=(ReceiverPin const&) = delete;
    ReceiverPin& operator=(ReceiverPin&&) = delete;
    ReceiverPin(ReceiverPin&& other) noexcept
        : target_(std::exchange(other.target_, nullptr)), operations_(other.operations_) {}
    ~ReceiverPin() noexcept {
        if (target_)
            operations_->release(target_);
    }
    explicit operator bool() const noexcept {
        return target_ != nullptr;
    }
    template <class T>
        requires std::derived_from<T, Sink>
    static ReceiverPin own(std::unique_ptr<T> sink) noexcept {
        return ReceiverPin(sink.release(), &ops<T, false>);
    }
    template <class F> static ReceiverPin callback(F fn) noexcept {
        static_assert(std::is_nothrow_move_constructible_v<F>);
        struct Callback final : Sink {
            F handler;
            explicit Callback(F f) noexcept : handler(transfer::move(f)) {}
            void resume(Output value) noexcept {
                handler(transfer::move(value));
            }
        };
        return own(storage::try_owner<Callback>(transfer::move(fn)));
    }
    template <class T>
        requires(std::derived_from<T, Sink> &&
                 requires(T* frame) {
                     { frame->retain() } noexcept;
                     { frame->release() } noexcept;
                 })
    static ReceiverPin retain_intrusive(T* frame) noexcept {
        if (!frame)
            return {};
        frame->retain();
        return ReceiverPin(frame, &ops<T, true>);
    }
    // Detach before invoking arbitrary code. A callback may admit another
    // operation or close the original pool on this very stack.
    [[nodiscard]] ReceiverPin take() noexcept {
        return ReceiverPin(std::exchange(target_, nullptr), operations_);
    }
    void resume(Output value) && noexcept {
        auto keep = take();
        if (!keep)
            std::terminate();
        keep.operations_->resume(keep.target_, transfer::move(value));
    }
};
}
