#pragma once
#include "transfer.hpp"
#include <cstdio>
#include <exception>
#include <tuple>
#include <type_traits>
#include <utility>
#if __has_include(<flux_foundry/memory/inplace_t.h>)
#include <flux_foundry/memory/inplace_t.h>
#else
#include <memory/inplace_t.h>
#endif

namespace pal::native_v1::ff_static {
// Bind values at dispatch and deliver them as locals at resume. No allocation,
// type erasure or shared state. Each copy of a copyable receiver owns its
// own slots. The enclosing operation still owns the single delivery right.
namespace detail {
template <class Index, class F, class... T> class Once;
template <std::size_t... I, class F, class... T>
class Once<std::index_sequence<I...>, F, T...> final {
    [[no_unique_address]] F receiver_;
    std::tuple<flux_foundry::inplace_t<T>...> inputs_;

  public:
    explicit Once(F receiver, T... values) noexcept
        : receiver_(transfer::move(receiver)), inputs_(transfer::move(values)...) {}
    template <class... Args>
        requires std::is_invocable_v<F, T..., Args...>
    auto operator()(Args... args) noexcept(std::is_nothrow_invocable_v<F, T..., Args...>) {
        if (!(bool(std::get<I>(inputs_)) && ...)) {
            std::fputs("native continuation consumed more than once\n", stderr);
            std::terminate();
        }
        return receiver_(std::get<I>(inputs_).steal()..., transfer::move(args)...);
    }
};
}
template <class F, class... T>
    requires(sizeof...(T) > 0)
[[nodiscard]] auto bind_once(F receiver, T... inputs) noexcept {
    static_assert(std::is_nothrow_move_constructible_v<F> &&
                  (std::is_nothrow_move_constructible_v<T> && ...));
    return detail::Once<std::index_sequence_for<T...>, F, T...>(transfer::move(receiver),
                                                                transfer::move(inputs)...);
}
}
