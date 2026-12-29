#pragma once
#include "transfer.hpp"
#include "pal_native/lane_pin.hpp"
#include "pal_native/receiver_pin.hpp"
#include <portal/async.h>
#include <memory>
#include <type_traits>

namespace pal::native_v1::lane {
// Portal's invocation protocol for a single FF owner. Submission and
// completion run on this lane, including synchronous/reentrant completions.
// There is no logical detach: a submitted operation owes a physical reply.
// Cancellation, where supported, is a separate method in the contract.
template <class R> class Invocation {
    using Reply = portal::async_result<R>;
    using Receiver = transport_detail::ReceiverPin<Reply>;
    class Completion;
    struct Operation {
        struct Operations {
            portal::async_submission (*submit)(Operation*, Completion) noexcept;
            void (*destroy)(Operation*) noexcept;
        };
        Operations const* table;
        explicit Operation(Operations const* ops) noexcept : table(ops) {}

      protected:
        ~Operation() = default;
    };
    struct Retire {
        void operator()(Operation* op) const noexcept {
            op->table->destroy(op);
        }
    };
    using Pending = std::unique_ptr<Operation, Retire>;
    struct State {
        Receiver receiver;
        Pending pending;
        explicit State(Receiver sink) noexcept : receiver(transfer::move(sink)) {}
    };
    using Credit = flux_foundry::lite_ptr<State>;
    class Completion {
        Credit credit_;

      public:
        using result_type = Reply;
        explicit Completion(Credit credit) noexcept : credit_(transfer::move(credit)) {}
        void finish(Reply result) const noexcept {
            // Taking the one delivery right before user code also tolerates a
            // callback freeing its own token. Stale tokens carry no delivery right.
            auto keep = credit_;
            auto reply = keep->receiver.take();
            if (!reply)
                return;
            // A reentrant completion finds no receiver. Keep the operation alive
            // through resume, then release it even if a stale token survives.
            transfer::move(reply).resume(transfer::move(result));
            keep->pending.reset();
        }
    };
    template <class Owner, class Fn> struct Binding final : Operation {
        Owner owner;
        Fn fn;
        static constexpr typename Operation::Operations methods{
            [](Operation* op, Completion done) noexcept {
                auto* binding = static_cast<Binding*>(op);
                return binding->fn(binding->owner, transfer::move(done));
            },
            [](Operation* op) noexcept {
                std::unique_ptr<Binding> retired(static_cast<Binding*>(op));
            }};
        Binding(Owner pin, Fn submit) noexcept
            : Operation(&methods), owner(transfer::move(pin)), fn(transfer::move(submit)) {}
    };
    Pending operation_;
    explicit Invocation(Pending operation) noexcept : operation_(transfer::move(operation)) {}

  public:
    using result_type = R;
    Invocation(Invocation&&) noexcept = default;
    Invocation(Invocation const&) = delete;
    Invocation& operator=(Invocation&&) = delete;
    template <class Owner, class Fn> static Invocation bind(Owner owner, Fn fn) {
        static_assert(
            std::is_nothrow_invocable_r_v<portal::async_submission, Fn, Owner, Completion>);
        if (!owner)
            std::terminate();
        return Invocation(
            Pending(std::make_unique<Binding<Owner, Fn>>(transfer::move(owner), transfer::move(fn))
                        .release()));
    }
    template <class F> void start(F handler) && noexcept {
        using Callback = transport_detail::Receiver<Reply>;
        struct Handler final : Callback {
            F fn;
            explicit Handler(F cb) noexcept : fn(transfer::move(cb)) {}
            void resume(Reply value) noexcept {
                fn(transfer::move(value));
            }
        };
        static_assert(std::is_nothrow_move_constructible_v<F>);
        auto operation = std::exchange(operation_, {});
        if (!operation)
            std::terminate();
        // Submission owns the request until it returns. Only a still
        // outstanding receipt takes over. Retained duplicate tokens cannot
        // keep the request alive after the receiver has been consumed.
        auto state = flux_foundry::make_lite_ptr<State>(
            Receiver::own(std::make_unique<Handler>(transfer::move(handler))));
        auto submitted = operation->table->submit(operation.get(), Completion(state));
        if (!submitted.accepted) {
            if (!state->receiver)
                std::terminate(); // cannot both complete and refuse
            Completion(state).finish(
                Reply(portal::async_error_tag, transfer::move(submitted).error));
        } else if (state->receiver)
            state->pending.reset(operation.release());
    }
};
}
