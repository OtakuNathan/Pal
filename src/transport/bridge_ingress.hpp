#pragma once
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include "../detail/blocking_replies.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <poll.h>
#include <unistd.h>
#include <utility>

namespace pal::native_v1::transport_detail {
// The blocking receipt exists only at the synchronous compatibility ABI.
// No producer gets an alias to any owner-local pool/connection state.
template <class Phase> struct OwnerIngress {
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    using Replies = ::pal::native_v1::detail::BlockingReplies<4096, 512>;
    using Ticket = Replies::Ticket;
    Replies replies;
    template <class T> void deliver(Ticket ticket, T value) noexcept {
        replies.complete(ticket, std::move(value));
    }
    template <class T> T take(Ticket ticket) noexcept {
        return replies.template take<T>(ticket);
    }
    std::optional<Executor> executor;
    // This is a published projection of the generated owner phase, not a
    // second lifecycle machine. The terminal handoff is release-published.
    std::atomic<Phase> status{Phase::Fresh};
    std::atomic<bool> finalized{false};
    int ready_read = -1, ready_write = -1;
    explicit OwnerIngress(std::size_t capacity)
        : replies(64 + 2 * std::min<std::size_t>(2016, capacity)) {
        int ends[2];
        if (::pipe(ends) == 0) {
            ready_read = ends[0];
            ready_write = ends[1];
            if (::fcntl(ready_read, F_SETFD, FD_CLOEXEC) < 0 ||
                ::fcntl(ready_write, F_SETFD, FD_CLOEXEC) < 0) {
                ::close(std::exchange(ready_read, -1));
                ::close(std::exchange(ready_write, -1));
            }
        }
    }
    ~OwnerIngress() {
        if (ready_read >= 0)
            ::close(ready_read);
        if (ready_write >= 0)
            ::close(ready_write);
    }
    void publish(Phase phase) noexcept {
        status.store(phase, std::memory_order_release);
        if (phase != Phase::Fresh && ready_write >= 0)
            ::close(std::exchange(ready_write, -1));
    }
    void finish() noexcept {
        finalized.store(true, std::memory_order_release);
        finalized.notify_all();
    }
    bool await_ready() noexcept {
        if (status.load(std::memory_order_acquire) == Phase::Fresh && ready_read >= 0) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            pollfd fd{ready_read, POLLIN, 0};
            for (;;) {
                auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     deadline - std::chrono::steady_clock::now())
                                     .count();
                if (remaining <= 0 || ::poll(&fd, 1, static_cast<int>(remaining)) >= 0 ||
                    errno != EINTR)
                    break;
            }
        }
        return status.load(std::memory_order_acquire) == Phase::Open;
    }
    template <class State, class F>
    std::optional<Ticket> enqueue(std::shared_ptr<State> keep, F fn) noexcept {
        auto current = status.load(std::memory_order_acquire);
        if (current != Phase::Open && current != Phase::Closing)
            return {};
        auto ticket = replies.try_reserve();
        if (!ticket)
            return {};
        Task task{[keep = std::move(keep), ticket = *ticket,
                   fn = std::move(fn)]() mutable noexcept { fn(*keep, ticket); }};
        if (executor->try_dispatch_batch(&task, 1) != 1) {
            replies.refuse(*ticket);
            return {};
        }
        return ticket;
    }
};
}
