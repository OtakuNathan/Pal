#pragma once
#include "journal.hpp"
#include "async_slot.hpp"
#include "../execution/owner_cell.hpp"
#include "../detail/blocking_replies.hpp"
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <semaphore>

namespace pal::native_v1::persistence {
// Dedicated FF storage lane: disk fsync and mmap replay cannot stall the
// resident or execution owner. All journal values and the scoped Lease
// authority live on this single consumer. Producer holds only a receipt.
class Lane {
    using Cell = execution::OwnerCell<Journal>;
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    struct Start {
        std::string root;
        Key key;
        bool read_only;
    };
    std::optional<Start> start_;
    std::unique_ptr<AsyncTransport> async_;
    ::pal::native_v1::detail::BlockingReplies<32, 256> replies_;
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> executor_;
    std::unique_ptr<Cell> cell_;
    Failure init_{Code::unavailable};
    bool started_ = false;
    static void entry(void* raw) noexcept {
        static_cast<Lane*>(raw)->run();
    }
    void run() noexcept {
        if (auto error = uv_loop_init(&loop_); error != 0) {
            init_.system = error;
            ready_.release();
            return;
        }
        executor_.emplace(std::nothrow, &loop_, 32, 16);
        if (executor_->error() != 0) {
            init_.system = executor_->error();
            executor_.reset();
            (void)uv_loop_close(&loop_);
            ready_.release();
            return;
        }
        cell_ = std::make_unique<Cell>(std::move(start_->root), std::move(start_->key),
                                       start_->read_only);
        start_.reset();
        init_ = {};
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        cell_->write([](Journal& journal) { journal.close(); });
        cell_.reset();
        if (uv_loop_close(&loop_) != 0)
            std::fputs("native journal FF loop close failed\n", stderr);
    }
    template <class F> Reply dispatch(F fn) noexcept {
        if (!init_.ok())
            return {init_};
        if (async_)
            return {{Code::unavailable}};
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return {{Code::busy}};
        Task task{[this, ticket = *ticket, fn = std::move(fn)]() mutable noexcept {
            replies_.complete(ticket, cell_->write(std::move(fn)));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1) {
            replies_.refuse(*ticket);
            return {{Code::busy}};
        }
        return replies_.take<Reply>(*ticket);
    }
    template <class F> Admission submit(F fn) noexcept {
        if (!init_.ok())
            return {init_};
        if (!async_)
            return {{Code::unavailable}};
        auto admission = async_->preview();
        if (!admission.failure.ok())
            return admission;
        auto ticket = admission.ticket;
        Task task{[this, ticket, fn = std::move(fn)]() mutable noexcept {
            async_->complete(ticket, cell_->write(std::move(fn)));
        }};
        if (executor_->try_dispatch_batch(&task, 1) != 1)
            return {{Code::busy}};
        // No caller can take until this owner-local admission returns. The
        // FF task may already publish; it never reads or changes the slot.
        if (!async_->admit(ticket)) {
            std::fputs("native journal admitted receipt lost its slot\n", stderr);
            std::terminate();
        }
        return admission;
    }

  public:
    Lane(std::string root, Key key, bool read_only, bool async_mode = false)
        : start_(Start{std::move(root), std::move(key), read_only}), replies_(async_mode ? 0 : 32) {
        if (!async_mode && !replies_) {
            init_.system = UV_ENOMEM;
            return;
        }
        if (async_mode) {
            async_ = std::make_unique<AsyncTransport>();
            init_ = async_->status();
            if (!init_.ok())
                return;
            init_ = {Code::unavailable};
        }
        if (auto error = uv_thread_create(&thread_, entry, this); error != 0) {
            init_.system = error;
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    Lane(Lane const&) = delete;
    Lane& operator=(Lane const&) = delete;
    ~Lane() {
        // Destruction is after the binding's last active call. FF drains
        // admitted work, then the native owner destroys its key and state.
        if (started_) {
            if (executor_)
                executor_->close();
            if (uv_thread_join(&thread_) != 0)
                std::terminate();
        }
        if (async_)
            async_->after_producer_join();
    }
    [[nodiscard]] Reply read() noexcept {
        return dispatch([](Journal& journal) { return journal.read(); });
    }
    [[nodiscard]] Reply save(PackedValue value, bool rebase) noexcept {
        return dispatch([value = std::move(value), rebase](Journal& journal) mutable {
            return journal.save(std::move(value), rebase);
        });
    }
    [[nodiscard]] Reply save_history(PackedValue shell, PackedValue history, bool rebase) noexcept {
        return dispatch([shell = std::move(shell), history = std::move(history),
                         rebase](Journal& journal) mutable {
            return journal.save_history(std::move(shell), std::move(history), rebase);
        });
    }
    [[nodiscard]] Reply reset(PackedValue value) noexcept {
        return dispatch([value = std::move(value)](Journal& journal) mutable {
            return journal.reset(std::move(value));
        });
    }
    [[nodiscard]] Admission submit_read() noexcept {
        return submit([](Journal& journal) { return journal.read(); });
    }
    [[nodiscard]] Admission submit_save(PackedValue value, bool rebase) noexcept {
        return submit([value = std::move(value), rebase](Journal& journal) mutable {
            return journal.save(std::move(value), rebase);
        });
    }
    [[nodiscard]] Admission submit_history(PackedValue shell, PackedValue history,
                                           bool rebase) noexcept {
        return submit([shell = std::move(shell), history = std::move(history),
                       rebase](Journal& journal) mutable {
            return journal.save_history(std::move(shell), std::move(history), rebase);
        });
    }
    [[nodiscard]] Admission submit_reset(PackedValue value) noexcept {
        return submit([value = std::move(value)](Journal& journal) mutable {
            return journal.reset(std::move(value));
        });
    }
    [[nodiscard]] int wake_fd() const noexcept {
        return async_ && init_.ok() ? async_->fd() : -1;
    }
    [[nodiscard]] Taken take(JournalNumber ticket) noexcept {
        return async_ && init_.ok() ? async_->take(ticket) : Taken{{Code::unavailable}};
    }
    [[nodiscard]] Failure close_async() noexcept {
        return async_ ? async_->close() : Failure{Code::unavailable};
    }
    [[nodiscard]] Failure status() const noexcept {
        return init_;
    }
};
}
