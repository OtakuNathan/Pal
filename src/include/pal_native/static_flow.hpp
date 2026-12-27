#pragma once
#include "transfer.hpp"
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#else
#include <flow/flow.h>
#endif

namespace pal::native_v1::ff_static {
// A continuation owns this slot until it runs. steal() destroys the
// stored value and supplies an ordinary local to the next operation.
template <class T> auto pending(T value) noexcept(std::is_nothrow_move_constructible_v<T>) {
    return flux_foundry::inplace_t<T>(transfer::move(value));
}

// FF supplies the inline executor and owns its lifetime. Build one blueprint
// per specialization and borrow it per submission. The default await keeps
// FF's inline fast path without exporting a pointer to mutable image storage.
template <class Awaitable> auto await_inline() noexcept {
    return flux_foundry::await<Awaitable>();
}
}
