#pragma once
#include <string_view>

namespace pal::native_v1::history {
enum class TableCode : int {
    ok = 0,
    missing = 1,
    duplicate = 2,
    stale = 3,
    invalid = 4,
    wrong_owner = 5,
    exhausted = 6,
    wrong_ticket = 7,
    syntax = 8,
    limit = 9,
    schema = 10,
    unsupported = 11,
    plan = 12,
    already_compacted = 13
};
struct TableOutcome {
    TableCode code = TableCode::ok;
    std::string_view diagnostic;
    explicit operator bool() const noexcept {
        return code == TableCode::ok;
    }
};
struct TableSuccess {
    TableOutcome outcome;
    bool seen = false;
};
}
