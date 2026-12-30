#pragma once
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/utf8_validate.hpp"
#include <algorithm>
#include "pal_native/transfer.hpp"
#include <variant>
#include <vector>

namespace pal::native_v1::channel::configuration {
// Persisted desired state only, never a claim that a provider is mounted.
// The generic roster deliberately omits provider-private bindings and
// settings; a physical adapter consumes only its own declared binding.
struct Endpoint {
    std::string id, kind;
    bool enabled{}, detached{};
    friend bool operator==(Endpoint, Endpoint) = default;
};
using Inventory = std::vector<Endpoint>;
struct Fault {
    int sqlite_code{};
};
using Read = std::variant<Inventory, Fault>;
inline constexpr char schema[] = R"sql(
  CREATE TABLE channel_endpoints (
    endpoint_id TEXT PRIMARY KEY NOT NULL, channel_kind TEXT NOT NULL,
    binding_key TEXT NOT NULL, enabled INTEGER NOT NULL,
    max_message_chars INTEGER, preferred_parse_mode TEXT,
    segment_by_default INTEGER NOT NULL, preserve_code_blocks INTEGER NOT NULL,
    supports_typing INTEGER NOT NULL, supports_receipt_marker INTEGER NOT NULL,
    supports_message_edit INTEGER NOT NULL, binding_metadata JSON NOT NULL,
    send_policy_blob JSON NOT NULL, created_at TEXT NOT NULL, updated_at TEXT NOT NULL,
    detached_at TEXT
  );
  CREATE UNIQUE INDEX channel_endpoints_kind_binding ON channel_endpoints(channel_kind,binding_key);
)sql";
inline bool valid_identity(std::string_view value) noexcept {
    return !value.empty() && value.size() <= 4096 && utf8::valid_utf8(value) &&
           value.find_first_not_of(" \t\r\n") != value.npos &&
           std::ranges::none_of(value, [](unsigned char c) { return c < 32 || c == 127; });
}
// Caller owns a coherent SQLite transaction or immutable staging file.
[[nodiscard]] inline Read read(sqlite3* db) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        db,
        "SELECT endpoint_id,channel_kind,enabled,detached_at IS NOT NULL FROM channel_endpoints ORDER BY endpoint_id COLLATE BINARY",
        -1, &raw, nullptr);
    sqlite::Statement query(raw);
    if (code != SQLITE_OK)
        return Fault{code};
    Inventory rows;
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        if (rows.size() >= 65536)
            return Fault{SQLITE_TOOBIG};
        auto id = sqlite::column_text(raw, 0), kind = sqlite::column_text(raw, 1);
        if (!id.valid || !id.value || !valid_identity(*id.value) || !kind.valid || !kind.value ||
            !valid_identity(*kind.value) || (!rows.empty() && rows.back().id >= *id.value) ||
            sqlite3_column_type(raw, 2) != SQLITE_INTEGER)
            return Fault{SQLITE_MISMATCH};
        auto enabled = sqlite3_column_int64(raw, 2);
        if (enabled != 0 && enabled != 1)
            return Fault{SQLITE_MISMATCH};
        rows.push_back({*transfer::move(id).value, *transfer::move(kind).value, enabled != 0,
                        sqlite3_column_int(raw, 3) != 0});
    }
    if (code != SQLITE_DONE)
        return Fault{code};
    if (code = sqlite3_finalize(query.release()); code != SQLITE_OK)
        return Fault{code};
    return rows;
}
[[nodiscard]] inline Read inspect(std::string path) {
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return Fault{code};
    // A single fixed projection is one implicit read transaction.
    auto result = read(raw);
    if (auto* failure = std::get_if<Fault>(&result))
        return *failure;
    auto* closing = db.release();
    if (code = sqlite3_close(closing); code != SQLITE_OK) {
        sqlite3_close_v2(closing);
        return Fault{code};
    }
    return result;
}
}
