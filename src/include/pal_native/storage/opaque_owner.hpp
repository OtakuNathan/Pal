#pragma once
#include "owner.hpp"
#include <memory>

namespace pal::native_v1::storage {
// Only the creator needs a complete T. Bind the matching destruction operation
// there, keeping all reads typed even in consumers that only see a declaration.
template <class T> using OpaqueOwner = std::unique_ptr<T, void (*)(T*) noexcept>;

template <class T> [[nodiscard]] OpaqueOwner<T> opaque(std::unique_ptr<T> owner) noexcept {
    return OpaqueOwner<T>(owner.release(),
                          [](T* released) noexcept { std::unique_ptr<T> retiring(released); });
}
template <class T, class... Args> [[nodiscard]] OpaqueOwner<T> make_opaque(Args... args) {
    return opaque(std::make_unique<T>(transfer::move(args)...));
}
template <class T, class... Args> [[nodiscard]] OpaqueOwner<T> try_opaque(Args... args) noexcept {
    return opaque(try_owner<T>(transfer::move(args)...));
}
}
