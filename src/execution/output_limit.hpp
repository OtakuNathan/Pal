#pragma once
#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <string>

namespace pal::native_v1::execution {
inline constexpr std::size_t shell_inline_chars = 8192;
inline constexpr std::size_t maximum_output_chars = 40000;
constexpr std::size_t output_limit(std::uint64_t requested) noexcept {
    return std::min<std::uint64_t>(requested, maximum_output_chars);
}
struct ObservationItem {
    std::string text;
    std::size_t max_output_chars{};
    std::string prefix{};
};
}
