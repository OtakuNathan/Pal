#pragma once
#include <cstddef>
#include <cstdint>

namespace pal::native_v1::persistence {
constexpr std::uint64_t max_record = 256ull * 1024 * 1024;
constexpr std::size_t max_nodes = 4'000'000;
}
