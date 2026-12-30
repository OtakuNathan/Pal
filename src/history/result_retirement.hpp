#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pal::native_v1::history {
// Exact closed-prefix logical result inventory. A null cut denotes a
// complete reset. No physical snapshot path or tool authority is present.
struct LogicalResultCut {
    std::uint64_t table, epoch;
    std::optional<std::uint64_t> whole;
    std::vector<std::string> before, removed;
    friend bool operator==(LogicalResultCut, LogicalResultCut) = default;
};
}
