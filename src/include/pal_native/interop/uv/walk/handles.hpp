#pragma once
#include <uv.h>
namespace pal::native_v1::interop {
// uv_walk invokes this typed visitor synchronously and does not retain it.
template <class Visitor> void visit_handles(uv_loop_t* loop, Visitor visitor) noexcept {
    uv_walk(
        loop,
        [](uv_handle_t* handle, void* context) noexcept {
            static_assert(noexcept((*static_cast<Visitor*>(context))(handle)));
            (*static_cast<Visitor*>(context))(handle);
        },
        &visitor);
}
}
