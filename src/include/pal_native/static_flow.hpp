#pragma once
#if __has_include(<flux_foundry/flow/flow.h>)
#include <flux_foundry/flow/flow.h>
#else
#include <flow/flow.h>
#endif
#include <type_traits>

namespace pal::native_v1::ff_static {
// The pinned FF zero-argument await() obtains a function-local runtime
// singleton. Its explicit executor overload is constexpr. Keep the exact
// built-in inline dispatcher type (and therefore FF's inline fast path),
// with one constant-initialized, stateless executor for this image.
using InlineResume = flux_foundry::flow_impl::inline_executor;
static_assert(std::is_empty_v<InlineResume> && std::is_trivially_destructible_v<InlineResume>);
inline constinit InlineResume inline_resume{};
template <class Awaitable> constexpr auto await_inline() noexcept {
    return flux_foundry::await<Awaitable>(&inline_resume);
}
}
