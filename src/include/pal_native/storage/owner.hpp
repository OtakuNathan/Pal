#pragma once
#include <cstdint>
#include "../transfer.hpp"
#include <memory>
#include <new>

namespace pal::native_v1::storage {
// Fallible owner factories for admission paths where OOM is a typed error.
// New storage goes directly into its matching default-delete owner.
template <class T, class... Args>
[[nodiscard]] std::unique_ptr<T> try_owner(Args... args) noexcept {
    return std::unique_ptr<T>(new (std::nothrow) T(transfer::move(args)...));
}
// At existing exception-enabled foreign boundaries, constructors may fail
// separately from the allocation. Keep their caller's error mapping intact.
template <class T, class... Args> [[nodiscard]] std::unique_ptr<T> try_construct(Args... args) {
    return std::unique_ptr<T>(new (std::nothrow) T(transfer::move(args)...));
}
template <class T> [[nodiscard]] std::unique_ptr<T[]> try_array(std::size_t count) noexcept {
    if (!count || count > static_cast<std::size_t>(PTRDIFF_MAX) / sizeof(T))
        return {};
    return std::unique_ptr<T[]>(new (std::nothrow) T[count]);
}
}
