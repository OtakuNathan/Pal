#pragma once
#include <uv.h>
#include <type_traits>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif

namespace pal::native_v1::interop {
// libuv defines a common uv_handle_t prefix for its concrete handles.
// Keep conversion at the libuv call site, with no ownership change.
template <class T>
    requires(std::is_same_v<T, uv_timer_t> || std::is_same_v<T, uv_check_t> ||
             std::is_same_v<T, uv_async_t> || std::is_same_v<T, uv_poll_t> ||
             std::is_same_v<T, uv_signal_t> || std::is_same_v<T, uv_process_t> ||
             std::is_same_v<T, uv_pipe_t>)
inline uv_handle_t* uv_handle(T* handle) noexcept {
    static_assert(alignof(T) >= alignof(uv_handle_t));
#ifdef PAL_LIMITED_CPP
    return lcpp::unsafe_reinterpret_cast<uv_handle_t*>(handle);
#else
    return reinterpret_cast<uv_handle_t*>(handle);
#endif
}
// uv_cancel accepts the common request prefix for work and filesystem requests.
template <class T>
    requires(std::is_same_v<T, uv_work_t> || std::is_same_v<T, uv_fs_t>)
inline uv_req_t* uv_request(T* work) noexcept {
    static_assert(alignof(T) >= alignof(uv_req_t));
#ifdef PAL_LIMITED_CPP
    return lcpp::unsafe_reinterpret_cast<uv_req_t*>(work);
#else
    return reinterpret_cast<uv_req_t*>(work);
#endif
}
}
