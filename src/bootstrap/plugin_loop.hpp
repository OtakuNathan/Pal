#pragma once
#include "../include/pal_native/transfer.hpp"
#include <uv.h>
#include <type_traits>
#include <lease/lease.hpp>
namespace pal::native_v1::bootstrap::sidecar_host {
using Id = std::uint64_t;
struct OwnerLoop final {
    mutable uv_loop_t loop{};
    mutable Id issued{};
    Id issue() const noexcept {
        return issued == UINT64_MAX ? 0 : ++issued;
    }
    int init_timer(uv_timer_t* timer) const noexcept {
        return uv_timer_init(&loop, timer);
    }
    // Start libuv work while the owner is borrowed. Completions run on the
    // owner loop and must drain before its teardown.
    template <class Start, class... Args> auto submit(Start start, Args... args) const noexcept {
        using Outcome = std::invoke_result_t<Start, uv_loop_t*, Args...>;
        static_assert(std::is_same_v<Outcome, int> || std::is_void_v<Outcome>);
        return start(&loop, transfer::move(args)...);
    }
    Id now() const noexcept {
        return uv_now(&loop);
    }
};
using Loop = lease::access::shared_access<OwnerLoop const>;

}
