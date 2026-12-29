#pragma once
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include "../detail/blocking_replies.hpp"
#include <algorithm>
#include "../detail/notification.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "pal_native/thread_affinity.hpp"
#include "pal_native/storage/owner.hpp"
#include <latch>
#include <cerrno>
#include <chrono>
#include "pal_native/interop/posix/open/file.hpp"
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
        replies.complete(ticket, transfer::move(value));
    }
    template <class T> T take(Ticket ticket) noexcept {
        return replies.template take<T>(ticket);
    }
    std::optional<Executor> executor;
    // This is a published projection of the generated owner phase, not a
    // second lifecycle machine. The terminal handoff is release-published.
    // The phase is monotone; check the latest published milestone first.
    detail::Notification opened, closing, joined, finalized;
    std::latch terminal_ready{1};
    Phase status() const noexcept {
        if (joined.sent())
            return Phase::Joined;
        if (closing.sent())
            return Phase::Closing;
        return opened.sent() ? Phase::Open : Phase::Fresh;
    }
    std::optional<ThreadAffinity> thread;
    bool on_owner() const noexcept {
        return thread && thread->here();
    }
    int ready_read = -1, ready_write = -1;
    explicit OwnerIngress(std::size_t capacity)
        : replies(64 + 2 * std::min<std::size_t>(2016, capacity)) {
        int ends[2];
        if (::pipe(ends) == 0) {
            ready_read = ends[0];
            ready_write = ends[1];
            if (!posix::close_on_exec(ready_read) || !posix::close_on_exec(ready_write)) {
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
        if (phase == Phase::Open)
            opened.notify();
        else if (phase == Phase::Closing)
            closing.notify();
        else if (phase == Phase::Joined)
            joined.notify();
        if (phase != Phase::Fresh && ready_write >= 0)
            ::close(std::exchange(ready_write, -1));
    }
    void finish() noexcept {
        if (!finalized.try_notify())
            std::terminate();
        terminal_ready.count_down();
    }
    bool await_ready() noexcept {
        if (status() == Phase::Fresh && ready_read >= 0) {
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
        return status() == Phase::Open;
    }
    template <class Pin, class F, class... Args> struct Dispatch;
    template <class Pin, class F> struct Dispatch<Pin, F> {
        Pin keep;
        Ticket ticket;
        F fn;
        void operator()() noexcept {
            fn(keep, ticket);
        }
    };
    template <class Pin, class F, class Payload> struct Dispatch<Pin, F, Payload> {
        Pin keep;
        Ticket ticket;
        F fn;
        Payload payload;
        void operator()() noexcept {
            fn(keep, ticket, std::exchange(payload, {}));
        }
    };
    template <class Pin, class F, class... Args>
    std::optional<Ticket> enqueue(Pin keep, F fn, Args... args) noexcept {
        auto current = status();
        if (current != Phase::Open && current != Phase::Closing)
            return {};
        auto ticket = replies.try_reserve();
        if (!ticket)
            return {};
        Task task{Dispatch<Pin, F, Args...>{transfer::move(keep), *ticket, transfer::move(fn),
                                            transfer::move(args)...}};
        if (executor->try_dispatch_batch(&task, 1) != 1) {
            replies.refuse(*ticket);
            return {};
        }
        return ticket;
    }
};
}
