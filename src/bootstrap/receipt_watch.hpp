#pragma once
#include <exception>
#include "pal_native/interop/uv/handle.hpp"

namespace pal::native_v1::bootstrap {
// One physical watch per independent exact receipt. Releasing a local
// watch does not consume or cancel the owner ticket; a later join may
// rearm it, including if its eventfd became readable in the meantime.
class ReceiptWatch {
    struct Waiter {
        int status = 0;
        bool closed = false;
    };
    static void receipt_closed(uv_handle_t* handle) noexcept {
        static_cast<Waiter*>(handle->data)->closed = true;
    }
    uv_loop_t* loop_;
    uv_poll_t handle_{};
    Waiter waiter_{};
    bool initialized_ = false;

  public:
    explicit ReceiptWatch(uv_loop_t* loop) : loop_(loop) {}
    ReceiptWatch(ReceiptWatch const&) = delete;
    ~ReceiptWatch() {
        if (!initialized_)
            return;
        if (!uv_is_closing(interop::uv_handle(&handle_))) {
            if (uv_poll_stop(&handle_))
                std::terminate();
            uv_close(interop::uv_handle(&handle_), receipt_closed);
        }
        while (!waiter_.closed)
            if (!uv_run(loop_, UV_RUN_ONCE) && !waiter_.closed)
                std::terminate();
    }
    [[nodiscard]] bool active() const noexcept {
        return initialized_;
    }
    [[nodiscard]] bool ready() const noexcept {
        return initialized_ && waiter_.closed;
    }
    [[nodiscard]] int arm(int fd) {
        if (initialized_ || fd < 0)
            return UV_EINVAL;
        waiter_.status = 0;
        waiter_.closed = false;
        if (auto code = uv_poll_init(loop_, &handle_, fd))
            return code;
        initialized_ = true;
        uv_handle_set_data(interop::uv_handle(&handle_), &waiter_);
        auto code = uv_poll_start(&handle_, UV_READABLE, [](uv_poll_t* handle, int status, int) {
            auto* waiter = static_cast<Waiter*>(handle->data);
            auto stopped = uv_poll_stop(handle);
            waiter->status = status ? status : stopped;
            uv_close(interop::uv_handle(handle), receipt_closed);
        });
        if (code) {
            waiter_.status = code;
            uv_close(interop::uv_handle(&handle_), receipt_closed);
        }
        return code;
    }
    [[nodiscard]] int take() {
        if (!ready())
            return UV_EINVAL;
        initialized_ = false;
        return waiter_.status;
    }
};

}
