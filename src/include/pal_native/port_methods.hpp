#pragma once
#include "transfer.hpp"
#include <type_traits>
namespace pal::native_v1::port {
template <class Api, class Impl, class Box> class Methods {
    friend Box;
    // A pointer to the concrete member determines the exact argument,
    // result, const and noexcept contract. Only the receiver is erased.

    template <auto Member, class R, bool Safe, class... Args>
    static consteval auto adapt(R (Impl::*)(Args...) noexcept(Safe)) {
        return +[](Api* self, Args... args) noexcept(Safe) -> R {
            if constexpr ((std::is_trivially_copyable_v<Args> && ...))
                return (Box::get(self)->*Member)(args...);
            else
                return (Box::get(self)->*Member)(transfer::move(args)...);
        };
    }
    template <auto Member, class R, bool Safe, class... Args>
    static consteval auto adapt(R (Impl::*)(Args...) const noexcept(Safe)) {
        return +[](Api const* self, Args... args) noexcept(Safe) -> R {
            if constexpr ((std::is_trivially_copyable_v<Args> && ...))
                return (Box::get(self)->*Member)(args...);
            else
                return (Box::get(self)->*Member)(transfer::move(args)...);
        };
    }
    template <auto Member> static consteval auto method() {
        return adapt<Member>(Member);
    }
};
}
