#pragma once
#include "settings_store.hpp"
#include <set>

namespace pal::native_v1::model::role_read {
inline constexpr unsigned contract_version = 1;
inline constexpr unsigned observation_contract_version = 1;
struct Capture {
    endpoints::Inventory catalogue;
    settings::SnapshotReceipt settings;
};
class Owner final {
    std::string path_;
    settings::Reply ready_{settings::Code::invalid};
    using Connection = std::variant<sqlite::Database, settings::Reply>;
    Connection open() const {
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(path_.c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX,
                                    nullptr);
        sqlite::Database db(raw);
        if (code != SQLITE_OK)
            return settings::detail::sqlite_failure(code);
        if ((code = sqlite3_busy_timeout(raw, 5000)) != SQLITE_OK)
            return settings::detail::sqlite_failure(code);
        if ((code = sqlite3_exec(raw, "PRAGMA query_only=ON", nullptr, nullptr, nullptr)) !=
            SQLITE_OK)
            return settings::detail::sqlite_failure(code);
        return db;
    }
    static endpoints::Inventory catalog_failure(settings::Reply value) {
        return {value.code, value.sqlite_code, "native role catalogue read refused"};
    }
    static Capture refusal(settings::Reply value) {
        return {catalog_failure(value), {value}};
    }
    static Capture observe(sqlite3* db) {
        if (auto code = sqlite3_exec(db, "BEGIN", nullptr, nullptr, nullptr); code != SQLITE_OK)
            return refusal(settings::detail::sqlite_failure(code));
        auto catalogue = endpoints::read_catalog(db, {true});
        if (catalogue.code != settings::Code::ok)
            return {std::move(catalogue), {{settings::Code::unavailable}}};
        std::vector<std::string> keys{"active_llm_endpoint_id"};
        std::set<std::string, std::less<>> identities;
        for (auto const& row : catalogue.rows) {
            if (row.endpoint_id.empty() || text::strip(row.endpoint_id) != row.endpoint_id ||
                !identities.insert(row.endpoint_id).second)
                return refusal({settings::Code::invalid});
            keys.push_back("think_level:" + row.endpoint_id);
        }
        settings::SnapshotReceipt values;
        values.current.reserve(keys.size());
        for (auto& key : keys) {
            auto value = settings::read_persisted_key(db, key);
            if (!value)
                return refusal(std::move(value));
            values.current.push_back({std::move(key), std::move(value.value)});
        }
        if (auto code = sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
            return refusal(settings::detail::sqlite_failure(code));
        return {std::move(catalogue), std::move(values)};
    }

  public:
    explicit Owner(unsigned version, std::string path) : path_(std::move(path)) {
        if (version != contract_version || path_.empty() || path_.find('\0') != path_.npos)
            return;
        auto opened = open();
        if (auto* failure = std::get_if<settings::Reply>(&opened)) {
            ready_ = *failure;
            return;
        }
        auto& db = std::get<sqlite::Database>(opened);
        // Admit the fixed schemas without materializing a preliminary
        // catalogue. The one actual role capture owns the read transaction.
        for (auto sql : {std::string(endpoints::catalog_detail::select_all) + " LIMIT 0",
                         std::string(settings::detail::select_sql) + " LIMIT 0"}) {
            sqlite3_stmt* raw = nullptr;
            auto code = sqlite3_prepare_v2(db.get(), sql.c_str(), -1, &raw, nullptr);
            sqlite::Statement statement(raw);
            if (code != SQLITE_OK) {
                ready_ = settings::detail::sqlite_failure(code);
                return;
            }
            if ((code = sqlite3_finalize(statement.release())) != SQLITE_OK) {
                ready_ = settings::detail::sqlite_failure(code);
                return;
            }
        }
        ready_ = {};
    }
    settings::Reply status() const {
        return ready_;
    }
    Capture capture() const {
        if (!ready_)
            return refusal(ready_);
        auto opened = open();
        if (auto* failure = std::get_if<settings::Reply>(&opened))
            return refusal(*failure);
        return observe(std::get<sqlite::Database>(opened).get());
    }
    // Exact current endpoint facts, plus only the additional observations
    // the caller explicitly requests. One read-only SQLite transaction.
    Capture observe_endpoint(std::string identity, bool include_aliases, bool read_active) const {
        if (!ready_)
            return refusal(ready_);
        if (identity.empty() || identity.find('\0') != std::string::npos)
            return refusal({settings::Code::invalid});
        auto opened = open();
        if (auto* failure = std::get_if<settings::Reply>(&opened))
            return refusal(*failure);
        auto& db = std::get<sqlite::Database>(opened);
        if (auto code = sqlite3_exec(db.get(), "BEGIN", nullptr, nullptr, nullptr);
            code != SQLITE_OK)
            return refusal(settings::detail::sqlite_failure(code));
        auto catalogue = endpoints::read_catalog(
            db.get(), {false},
            include_aliases ? std::nullopt : std::optional<std::string>(std::move(identity)));
        if (catalogue.code != settings::Code::ok)
            return {std::move(catalogue), {{settings::Code::unavailable}}};
        settings::SnapshotReceipt values;
        if (read_active) {
            auto active = settings::read_persisted_key(db.get(), "active_llm_endpoint_id");
            if (!active)
                return refusal(std::move(active));
            values.current.push_back({"active_llm_endpoint_id", std::move(active.value)});
        }
        if (auto code = sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr);
            code != SQLITE_OK)
            return refusal(settings::detail::sqlite_failure(code));
        return {std::move(catalogue), std::move(values)};
    }
    endpoints::Inventory catalog(bool enabled_only) const {
        if (!ready_)
            return catalog_failure(ready_);
        auto opened = open();
        if (auto* failure = std::get_if<settings::Reply>(&opened))
            return catalog_failure(*failure);
        return endpoints::read_catalog(std::get<sqlite::Database>(opened).get(), {enabled_only});
    }
    settings::SnapshotReceipt snapshot(std::vector<std::string> keys) const {
        if (!ready_)
            return {ready_};
        auto opened = open();
        if (auto* failure = std::get_if<settings::Reply>(&opened))
            return {*failure};
        auto& db = std::get<sqlite::Database>(opened);
        if (auto code = sqlite3_exec(db.get(), "BEGIN", nullptr, nullptr, nullptr);
            code != SQLITE_OK)
            return {settings::detail::sqlite_failure(code)};
        settings::SnapshotReceipt result;
        result.current.reserve(keys.size());
        for (auto& key : keys) {
            auto value = settings::read_persisted_key(db.get(), key);
            if (!value)
                return {std::move(value)};
            result.current.push_back({std::move(key), std::move(value.value)});
        }
        if (auto code = sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr);
            code != SQLITE_OK)
            return {settings::detail::sqlite_failure(code)};
        return result;
    }
    settings::Reply setting(std::string key) const {
        if (!ready_)
            return ready_;
        auto opened = open();
        if (auto* failure = std::get_if<settings::Reply>(&opened))
            return *failure;
        return settings::read_persisted_key(std::get<sqlite::Database>(opened).get(),
                                            std::move(key));
    }
};
}
