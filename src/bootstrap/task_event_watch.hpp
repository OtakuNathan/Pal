#pragma once
#include "../include/pal_native/storage/owner.hpp"
#include "task_event.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include <uv.h>

namespace pal::native_v1::bootstrap {
// Owner-loop only. libuv owns the final close callback. It must never
// dereference the channel or the producer after withdrawal.
class TaskEventWatch final {
    struct Close {
        template <class T> void operator()(T* handle) const noexcept {
            // After uv_close starts only this handle's allocation survives. Break
            // the application link before libuv takes custody of the final callback.
            uv_handle_set_data(interop::uv_handle(handle), handle);
            uv_close(interop::uv_handle(handle), [](uv_handle_t* closed) {
                std::unique_ptr<T> retired(static_cast<T*>(uv_handle_get_data(closed)));
            });
        }
    };
    std::unique_ptr<uv_poll_t, Close> poll_;
    std::unique_ptr<uv_timer_t, Close> retry_;
    uv_poll_cb readable_{};

  public:
    TaskEventWatch() = default;
    TaskEventWatch(TaskEventWatch const&) = delete;
    [[nodiscard]] explicit operator bool() const noexcept {
        return bool(poll_);
    }
    // Loop, data and callbacks are the libuv ABI. Both handles are ready
    // before publication. A failed start leaves no installed watcher.
    template <class Owner>
    [[nodiscard]] int attach(uv_loop_t* loop, int fd, Owner* data, uv_poll_cb readable) noexcept {
        if (poll_)
            return UV_EBUSY;
        if (!loop || fd < 0 || !data || !readable)
            return UV_EINVAL;
        auto poll = storage::try_owner<uv_poll_t>();
        auto timer = storage::try_owner<uv_timer_t>();
        if (!poll || !timer)
            return UV_ENOMEM;
        if (int rc = uv_poll_init(loop, poll.get(), fd))
            return rc;
        decltype(poll_) ready_poll(poll.release());
        if (int rc = uv_timer_init(loop, timer.get()))
            return rc;
        decltype(retry_) ready_timer(timer.release());
        uv_handle_set_data(interop::uv_handle(ready_poll.get()), data);
        uv_handle_set_data(interop::uv_handle(ready_timer.get()), data);
        if (int rc = uv_poll_start(ready_poll.get(), UV_READABLE, readable))
            return rc;
        poll_.reset(ready_poll.release());
        retry_.reset(ready_timer.release());
        readable_ = readable;
        return 0;
    }
    [[nodiscard]] int watch() noexcept {
        return poll_ ? uv_poll_start(poll_.get(), UV_READABLE, readable_) : UV_EINVAL;
    }
    [[nodiscard]] int retry(uv_timer_cb callback) noexcept {
        return retry_ && callback ? uv_timer_start(retry_.get(), callback, 1000, 0) : UV_EINVAL;
    }
    [[nodiscard]] int pause() noexcept {
        if (!poll_)
            return UV_EINVAL;
        if (int rc = uv_poll_stop(poll_.get()))
            return rc;
        return uv_timer_stop(retry_.get());
    }
    // The poll stays stopped throughout FF work, channel delivery, a
    // multi-part loan and receipt retry. Only a fresh empty read rearms it.
    [[nodiscard]] bool listening() const noexcept {
        return poll_ && uv_is_active(interop::uv_handle(poll_.get())) &&
               !uv_is_active(interop::uv_handle(retry_.get()));
    }
    [[nodiscard]] int withdraw() noexcept {
        if (!listening())
            return UV_EBUSY;
        if (int rc = uv_poll_stop(poll_.get()))
            return rc;
        close();
        return 0;
    }
    void close() noexcept {
        poll_.reset();
        retry_.reset();
        readable_ = nullptr;
    }
};
}
