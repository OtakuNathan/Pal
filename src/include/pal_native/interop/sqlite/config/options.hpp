#pragma once
#include <sqlite3.h>
namespace pal::native_v1::interop {
// sqlite3_db_config is variadic. Fix the argument pair (int, int*) and
// always tell SQLite the real pointer type even when no result is wanted.
inline int distrust_schema(sqlite3* db) noexcept {
    return sqlite3_db_config(db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, static_cast<int*>(nullptr));
}
inline int query_loading(sqlite3* db, int* enabled) noexcept {
    return sqlite3_db_config(db, SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, -1, enabled);
}
inline int enable_loading(sqlite3* db, bool enabled) noexcept {
    return sqlite3_db_config(db, SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, enabled ? 1 : 0,
                             static_cast<int*>(nullptr));
}
}
