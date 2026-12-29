#pragma once
#include "pal_native/bind_once.hpp"
#include "pal_native/interop/uv/thread/start.hpp"
#include "../include/pal_native/transfer.hpp"
#include "review_store.hpp"
#include "../execution/owner_cell.hpp"
#include "../detail/blocking_replies.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <cstdio>
#include <semaphore>

namespace pal::native_v1::memory::review {
// Dedicated storage owner lane. The synchronous Portal facade joins only
// its own receipt with the interpreter released; SQLite never touches a
// foreign thread or holds a Python callback.
class Lane final {
    using Cell = execution::OwnerCell<Store>;
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    std::optional<Open> input_;
    ::pal::native_v1::detail::BlockingReplies<16, 1024> replies_{16};
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    std::optional<Cell> owner_;
    std::optional<Status> init_;
    bool started_ = false;

    static void entry(Lane* self) noexcept {
        self->run();
    }
    void run() noexcept {
        owner_.emplace();
        init_.emplace(owner_->apply(std::exchange(input_, {}).value()));
        if (!init_->ok()) {
            owner_.reset();
            ready_.release();
            return;
        }
        if (auto error = uv_loop_init(&loop_); error != 0) {
            init_.emplace(Status{Code::unavailable, error});
            owner_.reset();
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, 32, 16);
        if (executor_->error() != 0) {
            init_.emplace(Status{Code::unavailable, executor_->error()});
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
            std::fputs("native review storage FF loop close failed\n", stderr);
    }

  public:
    explicit Lane(Open input) : input_(transfer::move(input)) {
        if (!replies_) {
            init_.emplace(Status{Code::unavailable, UV_ENOMEM});
            return;
        }
        if (auto error = interop::start_thread<Lane, entry>(&thread_, this); error != 0) {
            init_.emplace(Status{Code::unavailable, error});
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    Lane(Lane const&) = delete;
    Lane& operator=(Lane const&) = delete;
    ~Lane() {
        if (started_) {
            if (executor_)
                executor_->close();
            if (uv_thread_join(&thread_) != 0)
                std::terminate();
        }
    }
    [[nodiscard]] Status status() const noexcept {
        return *init_;
    }
    [[nodiscard]] Reply apply(Command value) noexcept {
        if (!init_->ok())
            return {*init_};
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return {{Code::busy}};
        Task task{ff_static::bind_once(
            [this, ticket = *ticket](auto value) noexcept {
                replies_.complete(ticket, owner_->apply(std::exchange(value, {})));
            },
            transfer::move(value))};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            replies_.refuse(*ticket);
            return {{Code::busy}};
        }
        return replies_.take<Reply>(*ticket);
    }
};
}
