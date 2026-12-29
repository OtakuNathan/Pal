#pragma once
#include <uv.h>
namespace pal::native_v1::interop {
// libuv borrows the typed owner until uv_thread_join. The entry point
// and its argument are paired here and cannot be supplied separately.
template <class Owner, void (*Run)(Owner*) noexcept>
[[nodiscard]] int start_thread(uv_thread_t* thread, Owner* owner) noexcept {
    return uv_thread_create(
        thread, [](void* context) noexcept { Run(static_cast<Owner*>(context)); }, owner);
}
}
