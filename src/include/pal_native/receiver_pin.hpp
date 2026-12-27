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
    virtual void resume(Output) noexcept = 0;
    virtual ~Receiver() = default;
};

// Admission consumes one delivery right. An FF frame already has its own
// lifetime protocol. A plain callback instead transfers its sole owner.
// Rejection, cancellation and completed delivery each consume the same pin.
template <class Output> class ReceiverPin {
    using Sink = Receiver<Output>;
    struct Credit {
        Sink* target{};
        void (*release)(Sink*) noexcept {};
    };
    std::unique_ptr<Sink> once_;
    Credit credit_{};
    ReceiverPin(std::unique_ptr<Sink> once, Credit credit) noexcept
        : once_(transfer::move(once)), credit_(credit) {}

  public:
    ReceiverPin() noexcept = default;
    ReceiverPin(ReceiverPin const&) = delete;
    ReceiverPin& operator=(ReceiverPin const&) = delete;
    ReceiverPin& operator=(ReceiverPin&&) = delete;
    ReceiverPin(ReceiverPin&& other) noexcept
        : once_(std::exchange(other.once_, nullptr)), credit_(std::exchange(other.credit_, {})) {}
    ~ReceiverPin() noexcept {
        if (credit_.target)
            credit_.release(credit_.target);
    }
    explicit operator bool() const noexcept {
        return once_ || credit_.target;
    }
    template <class T>
        requires std::derived_from<T, Sink>
    static ReceiverPin own(std::unique_ptr<T> sink) noexcept {
        return ReceiverPin(transfer::move(sink), {});
    }
    template <class F> static ReceiverPin callback(F fn) noexcept {
        static_assert(std::is_nothrow_move_constructible_v<F>);
        struct Callback final : Sink {
            F handler;
            explicit Callback(F f) noexcept : handler(transfer::move(f)) {}
            void resume(Output value) noexcept override {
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
        return ReceiverPin({},
                           Credit{frame, [](Sink* s) noexcept { static_cast<T*>(s)->release(); }});
    }
    // Detach before invoking arbitrary code. A callback may admit another
    // operation or close the original pool on this very stack.
    [[nodiscard]] ReceiverPin take() noexcept {
        return ReceiverPin(std::exchange(once_, nullptr), std::exchange(credit_, {}));
    }
    void resume(Output value) && noexcept {
        auto keep = take();
        if (!keep)
            std::terminate();
        auto* target = keep.once_ ? keep.once_.get() : keep.credit_.target;
        target->resume(transfer::move(value));
    }
};
}
