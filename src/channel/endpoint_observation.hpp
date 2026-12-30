#pragma once
#include "../include/pal_native/transfer.hpp"
#include "endpoint_configuration.hpp"
#include "local_endpoint.hpp"
#include <map>

namespace pal::native_v1::channel::configuration {
using Observed = std::map<std::string, std::variant<Endpoint, Fault>>;
using Inspection = std::variant<Observed, Fault>;
// One bounded, read-only statement observes just the requested hub identities.
// Provider-private settings and binding material never leave SQLite.
[[nodiscard]] inline Inspection observed(std::string path, std::vector<std::string> ids) {
    if (ids.empty())
        return Observed{};
    if (ids.size() > max_local_endpoints)
        return Fault{SQLITE_TOOBIG};
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return Fault{code};
    std::string sql =
        "SELECT endpoint_id,channel_kind,enabled,detached_at IS NOT NULL FROM channel_endpoints WHERE endpoint_id IN (?";
    for (size_t i = 1; i < ids.size(); ++i)
        sql += ",?";
    sql += ")";
    sqlite3_stmt* stmt = nullptr;
    code = sqlite3_prepare_v2(raw, sql.c_str(), -1, &stmt, nullptr);
    sqlite::Statement query(stmt);
    if (code != SQLITE_OK)
        return Fault{code};
    int at = 1;
    for (auto id = ids.begin(); id != ids.end(); ++id)
        if (code = sqlite::bind_text(stmt, at++, *id); code != SQLITE_OK)
            return Fault{code};
    Observed result;
    for (;;) {
        code = sqlite3_step(stmt);
        if (code != SQLITE_ROW)
            break;
        auto id = sqlite::column_text(stmt, 0), kind = sqlite::column_text(stmt, 1);
        if (!id.valid || !id.value || !valid_identity(*id.value) || result.contains(*id.value))
            return Fault{SQLITE_MISMATCH};
        auto enabled = sqlite3_column_int64(stmt, 2);
        if (!kind.valid || !kind.value || !valid_identity(*kind.value) ||
            sqlite3_column_type(stmt, 2) != SQLITE_INTEGER || (enabled != 0 && enabled != 1))
            result.emplace(*id.value, Fault{SQLITE_MISMATCH});
        else
            result.emplace(*id.value, Endpoint{*id.value, transfer::move(kind).value.value(),
                                               enabled != 0, sqlite3_column_int(stmt, 3) != 0});
    }
    if (code != SQLITE_DONE)
        return Fault{code};
    if (code = sqlite3_finalize(query.release()); code != SQLITE_OK)
        return Fault{code};
    if (code = sqlite3_close(raw); code != SQLITE_OK)
        return Fault{code};
    (void)db.release();
    return result;
}
}
