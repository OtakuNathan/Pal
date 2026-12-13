#pragma once
#include <sqlite3.h>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace pal::native_v1::sqlite {
struct DatabaseClose {
    void operator()(sqlite3* value) const noexcept {
        if (value)
            (void)sqlite3_close_v2(value);
    }
};
struct StatementClose {
    void operator()(sqlite3_stmt* value) const noexcept {
        if (value)
            (void)sqlite3_finalize(value);
    }
};
using Database = std::unique_ptr<sqlite3, DatabaseClose>;
using Statement = std::unique_ptr<sqlite3_stmt, StatementClose>;
inline int bind_text(sqlite3_stmt* statement, int at, std::string_view text) noexcept {
    if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return SQLITE_TOOBIG;
    return sqlite3_bind_text(statement, at, text.data(), static_cast<int>(text.size()),
                             SQLITE_TRANSIENT);
}
inline int bind_optional(sqlite3_stmt* statement, int at,
                         std::optional<std::string> value) noexcept {
    return value ? bind_text(statement, at, *value) : sqlite3_bind_null(statement, at);
}
struct Column {
    bool valid;
    std::optional<std::string> value;
};
inline Column column_text(sqlite3_stmt* statement, int index) {
    auto type = sqlite3_column_type(statement, index);
    if (type == SQLITE_NULL)
        return {true, {}};
    if (type != SQLITE_TEXT)
        return {false, {}};
    auto* text = sqlite3_column_text(statement, index);
    if (!text)
        return {false, {}};
    return {true, std::string(reinterpret_cast<char const*>(text),
                              static_cast<std::size_t>(sqlite3_column_bytes(statement, index)))};
}
}
