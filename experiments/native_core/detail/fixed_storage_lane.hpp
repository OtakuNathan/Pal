#pragma once
#include "../execution/owner_cell.hpp"
#include "../detail/blocking_replies.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <semaphore>
#include <cstdio>

namespace pal::native_v1::detail {
// Fixed storage command owner. Callers retain one typed lane; the
// producer owns its FF/Lease cell and detached completion slot.
template <class Owner, class Command, class Reply, class Status, class Code>
class FixedStorageLane final {
    using Cell = execution::OwnerCell<Owner>;
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    std::optional<std::string> input_;
    ::pal::native_v1::detail::BlockingReplies<16, 1024> replies_{16};
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    std::unique_ptr<Cell> owner_;
    Status init_{Code::unavailable};
    bool started_ = false;
    static void entry(void* raw) noexcept {
        static_cast<FixedStorageLane*>(raw)->run();
    }
    void run() noexcept {
        owner_ = std::make_unique<Cell>();
        init_ = owner_->write([path = std::move(*input_)](Owner& owner) mutable {
            return owner.configure(std::move(path));
        });
        input_.reset();
        if (!init_.ok()) {
            owner_.reset();
            ready_.release();
            return;
        }
        if (auto code = uv_loop_init(&loop_); code != 0) {
            init_ = {Code::unavailable, code};
            owner_.reset();
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, 32, 16);
        if (executor_->error() != 0) {
            init_ = {Code::unavailable, executor_->error()};
            executor_.reset();
            owner_.reset();
            (void)uv_loop_close(&loop_);
            ready_.release();
            return;
        }
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        owner_.reset();
        if (uv_loop_close(&loop_) != 0)
            std::fputs("native fixed storage FF loop close failed\n", stderr);
    }

  public:
    explicit FixedStorageLane(std::string path) : input_(std::move(path)) {
        if (!replies_) {
            init_ = {Code::unavailable, UV_ENOMEM};
            return;
        }
        if (auto code = uv_thread_create(&thread_, entry, this); code != 0) {
            init_ = {Code::unavailable, code};
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    FixedStorageLane(FixedStorageLane const&) = delete;
    FixedStorageLane& operator=(FixedStorageLane const&) = delete;
    ~FixedStorageLane() {
        if (started_) {
            if (executor_)
                executor_->close();
            if (uv_thread_join(&thread_) != 0)
                std::terminate();
        }
    }
    Status status() const noexcept {
        return init_;
    }
    Reply apply(Command value) noexcept {
        if (!init_.ok())
            return {init_};
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return {{Code::busy}};
        Task task{[this, ticket = *ticket, value = std::move(value)]() mutable noexcept {
            replies_.complete(ticket,
                              owner_->write([value = std::move(value)](Owner& owner) mutable {
                                  return owner.apply(std::move(value));
                              }));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            replies_.refuse(*ticket);
            return {{Code::busy}};
        }
        return replies_.take<Reply>(*ticket);
    }
};
}
