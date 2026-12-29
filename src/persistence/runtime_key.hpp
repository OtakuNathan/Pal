#pragma once
#include "format.hpp"

namespace pal::native_v1::persistence::runtime_key {
// The deployment key is never returned through Portal. Empty inspection is
// explicit and is valid only for a read-only journal with no resident state.
enum class Policy { require_existing, create_if_pristine, inspect_empty_journal };
struct Result {
    Failure failure;
    std::optional<Key> key;
};
[[nodiscard]] Result resolve(std::string root, Policy policy) noexcept;
}
