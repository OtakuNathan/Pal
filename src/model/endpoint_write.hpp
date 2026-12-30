#pragma once
#include "endpoint_inventory.hpp"

namespace pal::native_v1::model::endpoints {
// Offline mutations keep the same writer lock from catalogue validation
// through readback. Only the transaction owner closes the SQLite connection.
template <class Stage, class Fault> class OfflineWrite {
    sqlite::Database db_;

  public:
    std::optional<Fault> begin(std::string path) noexcept {
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX,
                                    nullptr);
        db_.reset(raw);
        if (code != SQLITE_OK)
            return Fault{Stage::open, settings::detail::sqlite_failure(code)};
        if (code = sqlite3_busy_timeout(raw, 5000); code != SQLITE_OK)
            return Fault{Stage::open, settings::detail::sqlite_failure(code)};
        if (sqlite3_exec(raw, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr) != SQLITE_OK)
            return Fault{Stage::open,
                         settings::detail::sqlite_failure(sqlite3_extended_errcode(raw))};
        if (sqlite3_exec(raw, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
            return Fault{Stage::begin,
                         settings::detail::sqlite_failure(sqlite3_extended_errcode(raw))};
        return {};
    }
    sqlite3* get() const noexcept {
        return db_.get();
    }
    Fault reject(Stage stage, settings::Reply status) noexcept {
        return {stage, settings::rollback_transaction(&db_, transfer::move(status), false)};
    }
    settings::Reply commit() noexcept {
        return settings::commit_transaction(&db_);
    }
};
}
