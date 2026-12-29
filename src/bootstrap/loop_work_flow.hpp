#pragma once
#include "pal_native/interop/uv/handle.hpp"
#include "../include/pal_native/transfer.hpp"
#include "loop_work.hpp"
#include "pal_native/resident.hpp"
#include "pal_native/static_flow.hpp"
#include <uv.h>
#include <openssl/crypto.h>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native loop work requires explicit outcomes
#endif
namespace pal::native_v1::bootstrap::loop_work {
struct WorkError {
    int system;
};
}
namespace flux_foundry {
template <> struct awaitable_creating_error<pal::native_v1::bootstrap::loop_work::WorkError> {
    static auto make() noexcept {
        return pal::native_v1::bootstrap::loop_work::WorkError{UV_ENOMEM};
    }
};
template <> struct async_submission_failed_error<pal::native_v1::bootstrap::loop_work::WorkError> {
    static auto make(int code) noexcept {
        return pal::native_v1::bootstrap::loop_work::WorkError{code};
    }
};
template <> struct cancel_error<pal::native_v1::bootstrap::loop_work::WorkError> {
    static auto make(cancel_kind) noexcept {
        return pal::native_v1::bootstrap::loop_work::WorkError{UV_ECANCELED};
    }
};
}
namespace pal::native_v1::bootstrap::loop_work {
template <class Work> struct Job {
    QueuePort loop;
    Work work;
};
template <class Work>
class Awaitable final
    : public flux_foundry::fast_awaitable_base<Awaitable<Work>, typename Work::Result, WorkError> {
    std::optional<Job<Work>> job_;
    std::optional<Work> input_;
    std::optional<typename Work::Result> result_;
    uv_work_t work_{};
    static void work(uv_work_t* request) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        self->result_.emplace(self->input_->apply());
        // libuv pool threads may outlive process-wide OpenSSL teardown.
        OPENSSL_thread_stop();
    }
    static void joined(uv_work_t* request, int status) noexcept {
        auto* self = static_cast<Awaitable*>(request->data);
        self->input_.reset();
        if (!status && self->result_)
            self->resume(async_result_type(flux_foundry::value_tag,
                                           *std::exchange(self->result_, std::nullopt)));
        else
            self->resume(
                async_result_type(flux_foundry::error_tag, WorkError{status ? status : UV_EIO}));
    }

  public:
    using async_result_type = flux_foundry::result_t<typename Work::Result, WorkError>;
    explicit Awaitable(flux_foundry::result_t<Job<Work>, WorkError> input) noexcept {
        if (input.has_value())
            job_.emplace(transfer::move(input).value());
    }
    bool available() const noexcept {
        return bool(job_);
    }

  private:
    int post() noexcept {
        auto queue = job_->loop;
        auto request = *std::exchange(job_, std::nullopt);
        input_.emplace(transfer::move(request).work);
        uv_req_set_data(interop::uv_request(&work_), this);
        // Only the owning payload is needed off-loop. Release the queue
        // port before any inline refusal can reenter the service.
        return queue->post(&work_, work, joined);
    }

  public:
    int submit() noexcept {
        auto code = post();
        if (code) {
            input_.reset();
            this->resume(async_result_type(flux_foundry::error_tag, WorkError{code}));
        }
        return 0;
    }
};
template <class Work> struct Receiver {
    using value_type = typename Awaitable<Work>::async_result_type;
    Port<typename Work::Result> port;
    void emplace(value_type result) noexcept {
        if (result.has_value())
            port->post(transfer::move(result).value());
        else
            port->post(result.error().system);
    }
};
template <class Work>
Enqueue run(Job<Work> job, Port<typename Work::Result> port,
            std::function<void(std::variant<typename Work::Result, int>)> done) noexcept {
    if (!port->reserve(transfer::move(done)))
        return Enqueue::full;
    static const auto blueprint = flux_foundry::make_blueprint<Job<Work>, WorkError>() |
                                  ff_static::await_inline<Awaitable<Work>>() | flux_foundry::end();
    auto runner = flux_foundry::make_runner_view(blueprint, Receiver<Work>{port});
    if (runner(transfer::move(job)))
        return Enqueue::queued;
    port->refuse();
    return Enqueue::full;
}
}
