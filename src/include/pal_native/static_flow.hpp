#pragma once
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#else
#include <flow/flow.h>
#endif

namespace pal::native_v1::ff_static {
// FF supplies the inline executor and owns its lifetime. Build one blueprint
// per specialization and borrow it per submission. The default await keeps
// FF's inline fast path without exporting a pointer to mutable image storage.
template <class Awaitable> auto await_inline() noexcept { return flux_foundry::await<Awaitable>(); }
}
