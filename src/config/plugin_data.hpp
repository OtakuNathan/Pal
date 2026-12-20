#pragma once
#include "pal_native/sqlite_helpers.hpp"
#include "../persistence/legacy_display.hpp"
#include "plugin_preferences.hpp"
#include <filesystem>
#include <array>
#include <variant>
#include <vector>

namespace pal::native_v1::config::plugin_data {
// Fixed persistence contract only. A row is not a plugin handle, import
// permission, lifecycle decision or authority to invoke a plugin.
enum class Code { ok, invalid, unavailable, busy, storage };
enum class Extent { not_applied, committed, rolled_back, unknown };
struct Status {
    Code code = Code::ok;
    int system{}, cleanup{};
    Extent extent = Extent::not_applied;
    bool ok() const noexcept {
        return code == Code::ok;
    }
};
struct Row {
    std::string id, entrypoint, version, path;
    bool enabled{}, attached{};
    std::string config, load_status;
    std::optional<std::string> error;
    std::string created, updated;
};
struct Get {
    std::string id;
};
struct List {
    bool enabled_only;
};
struct Discover {
    std::string id, entrypoint, version, path, timestamp;
    bool enabled;
};
struct Remove {
    std::string id;
};
struct Enabled {
    std::string id, timestamp;
    bool value;
};
struct Attached {
    std::string id, timestamp;
    bool value;
};
struct LoadStatus {
    std::string id, timestamp, value;
    std::optional<std::string> error;
};
struct Config {
    std::string id, timestamp, value;
};
struct PreferenceGet {
    std::string key;
};
struct PreferenceSet {
    std::string key, timestamp, value;
};
struct PreferenceDelete {
    std::string key;
};
using Command = std::variant<Get, List, Discover, Remove, Enabled, Attached, LoadStatus, Config,
                             PreferenceGet, PreferenceSet, PreferenceDelete>;
struct Reply {
    Status status{};
    std::vector<Row> rows{};
    std::optional<std::string> preference{};
};
inline Status failure(int code) {
    auto primary = code & 0xff;
    return {primary == SQLITE_BUSY || primary == SQLITE_LOCKED ? Code::busy : Code::storage, code};
}
inline bool text(std::string_view value, bool required = true) {
    return (!required || !value.empty()) && value.find('\0') == value.npos;
}
inline bool preference_key(std::string_view key) {
    for (auto prefix : {std::string_view("plugin.enabled:"), std::string_view("plugin.retained:")})
        if (key.starts_with(prefix) && text(key.substr(prefix.size())))
            return true;
    return false;
}
inline bool config_json(std::string_view value) {
    auto parsed = persistence::legacy_display::parse(value);
    return parsed && parsed->kind == persistence::legacy_display::Kind::object;
}
inline constexpr char columns[] =
    "plugin_id,entrypoint,version,filesystem_path,enabled,attached,config_blob,last_load_status,last_error,created_at,updated_at";
inline std::optional<Row> read_row(sqlite3_stmt* stmt) {
    std::array<sqlite::Column, 9> strings;
    constexpr int indices[]{0, 1, 2, 3, 6, 7, 8, 9, 10};
    for (std::size_t i = 0; i < strings.size(); ++i) {
        strings[i] = sqlite::column_text(stmt, indices[i]);
        if (!strings[i].valid || (!strings[i].value && i != 6))
            return {};
    }
    if (sqlite3_column_type(stmt, 4) != SQLITE_INTEGER ||
        sqlite3_column_type(stmt, 5) != SQLITE_INTEGER)
        return {};
    auto enabled = sqlite3_column_int64(stmt, 4), attached = sqlite3_column_int64(stmt, 5);
    if ((enabled != 0 && enabled != 1) || (attached != 0 && attached != 1) ||
        !text(*strings[0].value) || !config_json(*strings[4].value))
        return {};
    return Row{std::move(*strings[0].value),
               std::move(*strings[1].value),
               std::move(*strings[2].value),
               std::move(*strings[3].value),
               enabled != 0,
               attached != 0,
               std::move(*strings[4].value),
               std::move(*strings[5].value),
               std::move(strings[6].value),
               std::move(*strings[7].value),
               std::move(*strings[8].value)};
}
class Owner final {
    std::string path_;
    using Param = std::variant<std::string, int, std::nullptr_t>;
    using Params = std::vector<Param>;
    static std::variant<sqlite::Statement, Status> prepare(sqlite3* db, std::string sql,
                                                           Params values = {}) {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
        sqlite::Statement statement(raw);
        if (code != SQLITE_OK)
            return failure(code);
        for (std::size_t i = 0; i < values.size(); ++i) {
            code = std::visit(
                [&](auto value) {
                    using T = decltype(value);
                    if constexpr (std::is_same_v<T, std::string>)
                        return sqlite::bind_text(raw, static_cast<int>(i + 1), value);
                    else if constexpr (std::is_same_v<T, int>)
                        return sqlite3_bind_int(raw, static_cast<int>(i + 1), value);
                    else
                        return sqlite3_bind_null(raw, static_cast<int>(i + 1));
                },
                std::move(values[i]));
            if (code != SQLITE_OK)
                return failure(code);
        }
        return statement;
    }
    std::variant<sqlite::Database, Status> open() const {
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(path_.c_str(), &raw,
                                    SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, nullptr);
        sqlite::Database db(raw);
        if (code != SQLITE_OK)
            return failure(code);
        if ((code = sqlite3_busy_timeout(raw, 30000)) != SQLITE_OK)
            return failure(code);
        return db;
    }
    static Reply query(sqlite3* db, std::string where, Params values = {}) {
        auto prepared = prepare(db,
                                std::string("SELECT ") + columns + " FROM plugin_bundles " + where +
                                    " ORDER BY plugin_id COLLATE BINARY",
                                std::move(values));
        if (auto* error = std::get_if<Status>(&prepared))
            return {*error};
        auto stmt = std::get<sqlite::Statement>(std::move(prepared));
        Reply result;
        int code;
        while ((code = sqlite3_step(stmt.get())) == SQLITE_ROW) {
            auto row = read_row(stmt.get());
            if (!row)
                return {{Code::invalid}};
            result.rows.push_back(std::move(*row));
        }
        if (code != SQLITE_DONE)
            return {failure(code)};
        return result;
    }
    static Reply preference(sqlite3* db, std::string key) {
        auto prepared =
            prepare(db, "SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?1",
                    {std::move(key)});
        if (auto* error = std::get_if<Status>(&prepared))
            return {*error};
        auto stmt = std::get<sqlite::Statement>(std::move(prepared));
        auto code = sqlite3_step(stmt.get());
        if (code == SQLITE_DONE)
            return {};
        if (code != SQLITE_ROW)
            return {failure(code)};
        auto value = sqlite::column_text(stmt.get(), 0);
        if (!value.valid || !value.value || !persistence::legacy_display::parse(*value.value))
            return {{Code::invalid}};
        Reply result;
        result.preference = std::move(value.value);
        if ((code = sqlite3_step(stmt.get())) != SQLITE_DONE)
            return {failure(code)};
        return result;
    }
    static Status execute(sqlite3* db, std::string sql, Params values) {
        auto prepared = prepare(db, std::move(sql), std::move(values));
        if (auto* error = std::get_if<Status>(&prepared))
            return *error;
        auto stmt = std::get<sqlite::Statement>(std::move(prepared));
        auto code = sqlite3_step(stmt.get());
        return code == SQLITE_DONE ? Status{} : failure(code);
    }
    static Reply rollback(sqlite3* db, Reply result, bool commit_attempted = false) {
        if (sqlite3_get_autocommit(db)) {
            result.status.extent = commit_attempted ? Extent::unknown : Extent::rolled_back;
            return result;
        }
        auto code = sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        if (code == SQLITE_OK)
            result.status.extent = Extent::rolled_back;
        else {
            result.status.cleanup = code;
            result.status.extent = Extent::unknown;
        }
        return result;
    }
    template <class Work> static Reply transaction(sqlite3* db, Work work) {
        auto code = sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        if (code != SQLITE_OK)
            return {failure(code)};
        auto result = work();
        if (!result.status.ok())
            return rollback(db, std::move(result));
        code = sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
        if (code != SQLITE_OK)
            return rollback(db, Reply{failure(code)}, true);
        result.status.extent = Extent::committed;
        return result;
    }
    static Reply update(sqlite3* db, std::string id, std::string sql, Params values) {
        return transaction(db, [&]() -> Reply {
            if (auto status = execute(db, std::move(sql), std::move(values)); !status.ok())
                return {status};
            return query(db, "WHERE plugin_id=?1", {std::move(id)});
        });
    }

  public:
    // First-party preferences also exist on installations without third-party bundles.
    Status configure_preferences(std::string path) {
        if (!text(path))
            return {Code::invalid};
        path_ = std::move(path);
        auto candidate = open();
        if (auto* error = std::get_if<Status>(&candidate))
            return *error;
        auto db = std::get<sqlite::Database>(std::move(candidate));
        auto settings = prepare(
            db.get(),
            "SELECT setting_key,setting_value,updated_at FROM pal_runtime_settings LIMIT 0");
        if (auto* error = std::get_if<Status>(&settings))
            return *error;
        return {};
    }
    Status configure(std::string path) {
        if (!text(path))
            return {Code::invalid};
        path_ = std::move(path);
        auto candidate = open();
        if (auto* error = std::get_if<Status>(&candidate))
            return *error;
        auto db = std::get<sqlite::Database>(std::move(candidate));
        // Validate the existing declared schema without creating or modifying it.
        auto first =
            prepare(db.get(), std::string("SELECT ") + columns + " FROM plugin_bundles LIMIT 0");
        if (auto* error = std::get_if<Status>(&first))
            return *error;
        auto second = prepare(
            db.get(),
            "SELECT setting_key,setting_value,updated_at FROM pal_runtime_settings LIMIT 0");
        if (auto* error = std::get_if<Status>(&second))
            return *error;
        return {};
    }
    enum class BundleKind { channel, observer };
    Status set_bundle_preference(BundleKind kind, std::string id, std::string version, bool enabled,
                                 std::string timestamp) {
        if (!text(id) ||
            id.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != id.npos ||
            id == "." || id == ".." || !text(version) || !text(timestamp))
            return {Code::invalid};
        auto candidate = open();
        if (auto* error = std::get_if<Status>(&candidate))
            return *error;
        auto db = std::get<sqlite::Database>(std::move(candidate));
        auto* raw = db.get();
        return transaction(
                   raw,
                   [&]() -> Reply {
                       auto snapshot = plugins::read_snapshot(raw, false);
                       if (auto* fault = std::get_if<plugins::Fault>(&snapshot))
                           return {failure(fault->sqlite_code)};
                       if (!std::get<plugins::Snapshot>(snapshot).bundle_table_present) {
                           if (auto status = execute(raw, plugins::bundle_schema, {}); !status.ok())
                               return {status};
                       }
                       auto folder =
                           kind == BundleKind::channel ? "channel/providers" : "plugins/community";
                       auto path =
                           (std::filesystem::path(path_).parent_path() / folder / id).string();
                       auto config =
                           kind == BundleKind::observer
                               ? std::string("{}")
                               : R"({"module_id":"channel_provider.)" + id +
                                     R"(","lifecycle_protocol":"raii.v1","requires_ports":["channel:provider_manager"],"legacy_channel":true})";
                       auto written = execute(
                           raw,
                           "INSERT INTO plugin_bundles(plugin_id,entrypoint,version,filesystem_path,enabled,attached,config_blob,last_load_status,last_error,created_at,updated_at)"
                           " VALUES(?1,'',?2,?3,?4,?4,?5,CASE WHEN ?4=1 THEN 'attached' ELSE 'disabled' END,NULL,?6,?6)"
                           " ON CONFLICT(plugin_id) DO UPDATE SET enabled=excluded.enabled,attached=excluded.attached,last_load_status=excluded.last_load_status,updated_at=excluded.updated_at",
                           {id, version, path, int(enabled), config, timestamp});
                       if (!written.ok())
                           return {written};
                       if (sqlite3_changes(raw) != 1)
                           return {failure(SQLITE_CONSTRAINT)};
                       auto checked = query(raw, "WHERE plugin_id=?1", {id});
                       if (!checked.status.ok())
                           return checked;
                       if (checked.rows.size() != 1 || checked.rows[0].enabled != enabled ||
                           checked.rows[0].attached != enabled ||
                           checked.rows[0].updated != timestamp)
                           return {failure(SQLITE_CONSTRAINT)};
                       return {};
                   })
            .status;
    }
    // An installation may have no bundle table yet. Check the path inside
    // the deletion transaction so a changed registration is never erased.
    Reply installation(std::string id, std::string expected_path, bool forget = false) {
        if (!text(id) || !text(expected_path))
            return {{Code::invalid}};
        auto candidate = open();
        if (auto* failure = std::get_if<Status>(&candidate))
            return {*failure};
        auto db = std::get<sqlite::Database>(std::move(candidate));
        auto work = [&]() -> Reply {
            auto found =
                prepare(db.get(),
                        "SELECT 1 FROM sqlite_master WHERE type='table' AND name='plugin_bundles'");
            if (auto* error = std::get_if<Status>(&found))
                return {*error};
            auto statement = std::get<sqlite::Statement>(std::move(found));
            int rc = sqlite3_step(statement.get());
            if (rc == SQLITE_DONE)
                return {};
            if (rc != SQLITE_ROW)
                return {failure(rc)};
            statement.reset();
            auto existing = query(db.get(), "WHERE plugin_id=?1", {id});
            if (!existing.status.ok() || existing.rows.empty())
                return existing;
            if (existing.rows.size() != 1 || existing.rows.front().path != expected_path)
                return {{Code::invalid}};
            if (!forget)
                return existing;
            auto removed = execute(
                db.get(), "DELETE FROM plugin_bundles WHERE plugin_id=?1 AND filesystem_path=?2",
                {id, expected_path});
            if (!removed.ok())
                return {removed};
            auto check = query(db.get(), "WHERE plugin_id=?1", {id});
            if (!check.status.ok())
                return check;
            if (sqlite3_changes(db.get()) != 1 || !check.rows.empty())
                return {failure(SQLITE_CONSTRAINT)};
            return {};
        };
        if (forget)
            return transaction(db.get(), work);
        return work();
    }
    Reply apply(Command command) {
        auto candidate = open();
        if (auto* error = std::get_if<Status>(&candidate))
            return {*error};
        auto db = std::get<sqlite::Database>(std::move(candidate));
        return std::visit(
            [&](auto value) -> Reply {
                using T = decltype(value);
                auto* raw = db.get();
                if constexpr (std::is_same_v<T, List>) {
                    return query(raw, value.enabled_only ? "WHERE enabled=1" : "");
                } else if constexpr (std::is_same_v<T, PreferenceGet> ||
                                     std::is_same_v<T, PreferenceSet> ||
                                     std::is_same_v<T, PreferenceDelete>) {
                    if (!preference_key(value.key))
                        return {{Code::invalid}};
                    if constexpr (std::is_same_v<T, PreferenceGet>)
                        return preference(raw, std::move(value.key));
                    else if constexpr (std::is_same_v<T, PreferenceSet>) {
                        if (!text(value.timestamp) ||
                            !persistence::legacy_display::parse(value.value))
                            return {{Code::invalid}};
                        return transaction(raw, [&]() -> Reply {
                            auto written = execute(
                                raw,
                                "INSERT INTO pal_runtime_settings(setting_key,setting_value,updated_at) VALUES(?1,?2,?3) "
                                "ON CONFLICT(setting_key) DO UPDATE SET setting_value=excluded.setting_value,updated_at=excluded.updated_at",
                                {value.key, value.value, value.timestamp});
                            if (!written.ok())
                                return {written};
                            // RAISE(IGNORE) returns SQLITE_DONE. AFTER triggers can also rewrite the row.
                            if (sqlite3_changes(raw) != 1)
                                return {failure(SQLITE_CONSTRAINT)};
                            auto verified = prepare(
                                raw,
                                "SELECT 1 FROM pal_runtime_settings WHERE setting_key=?1 AND setting_value COLLATE BINARY=?2 AND updated_at COLLATE BINARY=?3",
                                {std::move(value.key), std::move(value.value),
                                 std::move(value.timestamp)});
                            if (auto* error = std::get_if<Status>(&verified))
                                return {*error};
                            auto stmt = std::get<sqlite::Statement>(std::move(verified));
                            auto rc = sqlite3_step(stmt.get());
                            if (rc != SQLITE_ROW)
                                return {failure(rc == SQLITE_DONE ? SQLITE_CONSTRAINT : rc)};
                            rc = sqlite3_step(stmt.get());
                            if (rc != SQLITE_DONE)
                                return {failure(rc == SQLITE_ROW ? SQLITE_CONSTRAINT : rc)};
                            return {};
                        });
                    } else
                        return transaction(raw, [&]() -> Reply {
                            return {execute(raw,
                                            "DELETE FROM pal_runtime_settings WHERE setting_key=?1",
                                            {std::move(value.key)})};
                        });
                } else {
                    if (!text(value.id))
                        return {{Code::invalid}};
                    if constexpr (std::is_same_v<T, Get>)
                        return query(raw, "WHERE plugin_id=?1", {std::move(value.id)});
                    else if constexpr (std::is_same_v<T, Remove>)
                        return transaction(raw, [&]() -> Reply {
                            return {execute(raw, "DELETE FROM plugin_bundles WHERE plugin_id=?1",
                                            {std::move(value.id)})};
                        });
                    else {
                        if (!text(value.timestamp))
                            return {{Code::invalid}};
                        auto id = value.id;
                        if constexpr (std::is_same_v<T, Discover>) {
                            if (!text(value.entrypoint, false) || !text(value.version, false) ||
                                !text(value.path, false))
                                return {{Code::invalid}};
                            return update(
                                raw, std::move(id),
                                "INSERT INTO plugin_bundles(plugin_id,entrypoint,version,filesystem_path,enabled,attached,config_blob,last_load_status,last_error,created_at,updated_at)"
                                " VALUES(?1,?2,?3,?4,?5,0,'{}','discovered',NULL,?6,?6) ON CONFLICT(plugin_id) DO UPDATE SET entrypoint=excluded.entrypoint,version=excluded.version,filesystem_path=excluded.filesystem_path,updated_at=excluded.updated_at",
                                {std::move(value.id), std::move(value.entrypoint),
                                 std::move(value.version), std::move(value.path),
                                 int(value.enabled), std::move(value.timestamp)});
                        } else if constexpr (std::is_same_v<T, Enabled>)
                            return update(
                                raw, std::move(id),
                                "UPDATE plugin_bundles SET enabled=?1,updated_at=?2,last_load_status=CASE WHEN ?1=0 THEN 'disabled' ELSE last_load_status END WHERE plugin_id=?3",
                                {int(value.value), std::move(value.timestamp),
                                 std::move(value.id)});
                        else if constexpr (std::is_same_v<T, Attached>)
                            return update(
                                raw, std::move(id),
                                "UPDATE plugin_bundles SET attached=?1,updated_at=?2,last_load_status=CASE WHEN ?1=1 THEN 'attached' ELSE 'detached' END WHERE plugin_id=?3",
                                {int(value.value), std::move(value.timestamp),
                                 std::move(value.id)});
                        else if constexpr (std::is_same_v<T, LoadStatus>) {
                            if (!text(value.value))
                                return {{Code::invalid}};
                            Param error =
                                value.error ? Param(std::move(*value.error)) : Param(nullptr);
                            return update(
                                raw, std::move(id),
                                "UPDATE plugin_bundles SET last_load_status=?1,last_error=?2,updated_at=?3 WHERE plugin_id=?4",
                                {std::move(value.value), std::move(error),
                                 std::move(value.timestamp), std::move(value.id)});
                        } else {
                            if (!config_json(value.value))
                                return {{Code::invalid}};
                            return update(
                                raw, std::move(id),
                                "UPDATE plugin_bundles SET config_blob=?1,updated_at=?2 WHERE plugin_id=?3",
                                {std::move(value.value), std::move(value.timestamp),
                                 std::move(value.id)});
                        }
                    }
                }
            },
            std::move(command));
    }
};
}
