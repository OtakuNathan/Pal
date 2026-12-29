#pragma once
#include "pal_native/transfer.hpp"
#include <memory>

namespace pal::native_v1::storage {
// Only the creator needs a complete T. Bind the matching destruction operation
// there, keeping all reads typed even in consumers that only see a declaration.
template <class T> using OpaqueOwner = std::unique_ptr<T, void (*)(T*) noexcept>;

template <class T, class... Args> [[nodiscard]] OpaqueOwner<T> make_opaque(Args... args) {
  auto owner = std::make_unique<T>(transfer::move(args)...);
  return OpaqueOwner<T>(owner.release(), [](T* released) noexcept {
    std::unique_ptr<T> retiring(released);
  });
}
}
