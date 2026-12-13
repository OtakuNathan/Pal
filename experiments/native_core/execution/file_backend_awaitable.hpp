#pragma once
#include "logical_state.hpp"
#include "file_cancellation.hpp"
#include <uv.h>
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#else
#include <flow/flow.h>
#endif
namespace pal::native_v1::execution::file_backend {
struct FlowFailure {
    file_cancellation::Kind cancellation = file_cancellation::Kind::none;
};
template <class Operation> struct Job {
    uv_loop_t* loop;
    std::unique_ptr<typename Operation::State> owner;
    lease::access::exclusive_access<typename Operation::State> access;
    file_cancellation::Control control;
    Job(uv_loop_t* lane, std::unique_ptr<typename Operation::State> state,
        file_cancellation::Control cancellation)
        : loop(lane), owner(std::move(state)), access(lease::access::make_rw(*owner)),
          control(std::move(cancellation)) {}
    Job(Job&&) noexcept = default;
    Job(Job const&) = delete;
};
template <class Operation> using Completion = flux_foundry::result_t<Job<Operation>, FlowFailure>;
// The FF frame is the sole owner. libuv's work/after-work handoff serializes
// the Lease writer: the lane never touches mutable state while work owns it.
template <class Operation>
class Awaitable final
    : public flux_foundry::awaitable_base<Awaitable<Operation>, Job<Operation>, FlowFailure> {
    using Base = flux_foundry::awaitable_base<Awaitable<Operation>, Job<Operation>, FlowFailure>;
    Job<Operation> job_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        if (file_cancellation::kind(self->job_.control) != file_cancellation::Kind::none)
            return;
        self->job_.access.write([](typename Operation::State& state) noexcept {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
            try {
#endif
                Operation::perform(state);
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
            } catch (...) {
                Operation::allocation_failed(state);
            }
#endif
        });
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        self->job_.access.write([status](typename Operation::State& state) noexcept {
            Operation::joined(state, status);
        });
        self->resume(Completion<Operation>(flux_foundry::value_tag, std::move(self->job_)));
        self->release();
    }

  public:
    using async_result_type = Completion<Operation>;
    static constexpr bool support_cancel = true;
    explicit Awaitable(Completion<Operation>&& input) noexcept : job_(std::move(input).value()) {}
    bool available() const noexcept {
        return true;
    }
    void cancel() noexcept {
        (void)uv_cancel(reinterpret_cast<uv_req_t*>(&work_));
    }
    // FF owns the cancel flag and serializes the handler with submission. This
    // backend hook requests cancellation without treating it as physical join.
    // FF's ordinary eager cancel handler would complete before libuv releases
    // work_; reuse its lifetime/resume machinery but publish only after-work.
    struct Delegate : Base::access_delegate {
        Awaitable* operation;
        void provide_cancel_handler(
            flux_foundry::detail::flow_async_cancel_handler_t* handler,
            flux_foundry::detail::flow_async_notify_handler_dropped_t* dropped,
            flux_foundry::detail::flow_async_cancel_param_t* parameter) noexcept {
            operation->retain();
            *parameter = operation;
            *handler = [](void* value, flux_foundry::cancel_kind) noexcept {
                static_cast<Awaitable*>(value)->cancel();
            };
            *dropped = [](void* value) noexcept { static_cast<Awaitable*>(value)->release(); };
        }
    };
    using access_delegate = Delegate;
    Delegate delegate() noexcept {
        return {Base::delegate(), this};
    }
    int submit() noexcept {
        this->retain();
        job_.access.write(
            [](typename Operation::State& state) noexcept { Operation::queue(state); });
        work_.data = this;
        const auto code = job_.loop ? uv_queue_work(job_.loop, &work_, work, joined) : UV_EINVAL;
        if (code) {
            job_.access.write([code](typename Operation::State& state) noexcept {
                Operation::refused(state, code);
            });
            this->resume(Completion<Operation>(flux_foundry::value_tag, std::move(job_)));
            this->release();
        }
        return 0;
    }
};
inline constinit flux_foundry::flow_impl::inline_executor inline_resume{};
template <class Operation> inline constexpr auto blueprint() noexcept {
    // Collect the owning physical result directly at end(). A cancel-sensitive
    // node after await could replace an applied write's value with a bare error.
    return flux_foundry::make_blueprint<Job<Operation>, FlowFailure>() |
           flux_foundry::via(&inline_resume) |
           flux_foundry::await<Awaitable<Operation>>(&inline_resume) | flux_foundry::end();
}
template <class Operation, class Receiver>
void start(uv_loop_t* loop, typename Operation::Request request, Receiver receiver,
           file_cancellation::Control control = {}) noexcept {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
    try {
#endif
        if (!control)
            control = file_cancellation::make();
        if (!control) {
            receiver.emplace(flux_foundry::error_t<FlowFailure>{FlowFailure{}});
            return;
        }
        receiver.control = control;
        auto state = Operation::prepare(std::move(request));
        if (!state) {
            receiver.emplace(flux_foundry::error_t<FlowFailure>{FlowFailure{}});
            return;
        }
        Job<Operation> job(loop, std::move(state), control);
        static constexpr auto plan = blueprint<Operation>();
        using View = decltype(flux_foundry::runner_impl::borrow_blueprint(plan));
        flux_foundry::flow_runner<std::remove_cv_t<decltype(plan)>, Receiver,
                                  file_cancellation::Control, View>
            runner(flux_foundry::runner_impl::borrow_blueprint(plan), std::move(control), receiver);
        if (!runner(std::move(job)))
            receiver.emplace(flux_foundry::error_t<FlowFailure>{FlowFailure{}});
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
    } catch (...) {
        receiver.emplace(flux_foundry::error_t<FlowFailure>{FlowFailure{}});
    }
#endif
}
template <class Operation, class Sink> struct Receiver {
    using value_type = Completion<Operation>;
    Sink sink;
    file_cancellation::Control control{};
    void emplace(Completion<Operation>&& input) noexcept {
        using R = logical::Receipt<typename Operation::Result>;
        if (input.has_error()) {
            const auto cancelled = input.error().cancellation;
            if (cancelled != file_cancellation::Kind::none)
                sink(R{logical::Code::ok, Operation::cancelled_result(cancelled)});
            else
                sink(R{logical::Code::allocation_failed});
        } else {
            auto job = std::move(input).value();
            const auto cancelled = file_cancellation::kind(control);
            auto value = job.access.write([cancelled](typename Operation::State& state) noexcept {
                if (cancelled != file_cancellation::Kind::none)
                    Operation::cancelled(state, cancelled);
                return Operation::consume(state);
            });
            sink(R{logical::Code::ok, std::move(value)});
        }
    }
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::execution::file_backend::FlowFailure> {
    static pal::native_v1::execution::file_backend::FlowFailure make() noexcept {
        return {};
    }
};
template <>
struct async_submission_failed_error<pal::native_v1::execution::file_backend::FlowFailure> {
    static pal::native_v1::execution::file_backend::FlowFailure make(int) noexcept {
        return {};
    }
};
template <> struct cancel_error<pal::native_v1::execution::file_backend::FlowFailure> {
    static pal::native_v1::execution::file_backend::FlowFailure make(cancel_kind kind) noexcept {
        using Kind = pal::native_v1::execution::file_cancellation::Kind;
        return {kind == cancel_kind::hard ? Kind::hard : Kind::soft};
    }
};
}
