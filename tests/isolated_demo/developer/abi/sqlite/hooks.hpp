#pragma once
#include <sqlite3.h>

// sqlite3_auto_extension requires a converted function pointer, and its
// hooks use void* contexts. Only the trace carries data, the sqlite3*
// borrowed from the connection being traced. No fixture policy lives here.
namespace fixture::sqlite {
template <int (*Init)(sqlite3*)> class Extension final {
    static int start(sqlite3* db, char**, sqlite3_api_routines const*) noexcept {
        return Init(db);
    }
    static auto entry() noexcept {
        return reinterpret_cast<void (*)()>(start);
    }

  public:
    static int install() noexcept {
        return sqlite3_auto_extension(entry());
    }
    static int withdraw() noexcept {
        return sqlite3_cancel_auto_extension(entry());
    }
};
template <int (*Commit)()> void on_commit(sqlite3* db) noexcept {
    sqlite3_commit_hook(db, [](void*) noexcept { return Commit(); }, nullptr);
}
template <int (*After)()> void on_wal(sqlite3* db) noexcept {
    sqlite3_wal_hook(
        db, [](void*, sqlite3*, char const*, int) noexcept { return After(); }, nullptr);
}
template <void (*Before)(sqlite3*)> int on_statement(sqlite3* db) noexcept {
    return sqlite3_trace_v2(
        db, SQLITE_TRACE_STMT,
        [](unsigned, void* connection, void*, void*) noexcept {
            Before(static_cast<sqlite3*>(connection));
            return 0;
        },
        db);
}
template <int (*Check)(int)> int authorize(sqlite3* db) noexcept {
    return sqlite3_set_authorizer(
        db,
        [](void*, int op, char const*, char const*, char const*, char const*) noexcept {
            return Check(op);
        },
        nullptr);
}
}
