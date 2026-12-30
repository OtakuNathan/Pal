#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/utf8_validate.hpp"
#include <variant>
#include <vector>

namespace pal::native_v1::config::plugins {
// Cold configuration, not live publication. Do not read entrypoint,
// filesystem path, arbitrary plugin config or previous process attachment.
struct Preference {
    std::string id;
    std::optional<bool> enabled;
};
struct Bundle {
    std::string id, version;
    bool enabled{};
};
struct Snapshot {
    bool bundle_table_present{};
    std::vector<Preference> preferences;
    std::vector<Bundle> bundles;
    std::vector<Preference> retained;
};
enum class Stage { open, begin, schema, preferences, bundles, commit, close, retained };
struct Fault {
    Stage stage;
    int sqlite_code{};
};
using Read = std::variant<Snapshot, Fault>;
// The persisted legacy layout is retained. This is the desired-state
// database only, not a manifest loader or a runtime registry.
inline constexpr char bundle_schema[] = R"sql(
  CREATE TABLE plugin_bundles (
    plugin_id TEXT PRIMARY KEY NOT NULL, entrypoint TEXT NOT NULL,
    version TEXT NOT NULL, filesystem_path TEXT NOT NULL,
    enabled INTEGER NOT NULL, attached INTEGER NOT NULL,
    config_blob JSON NOT NULL, last_load_status TEXT NOT NULL,
    last_error TEXT, created_at TEXT NOT NULL, updated_at TEXT NOT NULL
  );
)sql";
namespace detail {
inline bool text_valid(std::string_view text) {
    return !text.empty() && text.size() <= 4096 && text.find('\0') == text.npos &&
           utf8::valid_utf8(text);
}
template <class Consumer>
std::optional<Fault> rows(sqlite3* db, const char* sql, Stage stage, Consumer consume) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK)
        return Fault{stage, code};
    std::size_t count = 0;
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        if (++count > 65536 || !consume(raw))
            return Fault{stage, SQLITE_MISMATCH};
    }
    if (code != SQLITE_DONE)
        return Fault{stage, code};
    if (code = sqlite3_finalize(statement.release()); code != SQLITE_OK)
        return Fault{stage, code};
    return {};
}
struct BooleanSetting {
    bool valid{};
    std::optional<bool> enabled;
};
inline BooleanSetting boolean_text(std::string_view value) {
    // JSON null selects the manifest default. Invalid input never does.
    auto first = value.find_first_not_of(" \t\r\n");
    if (first == value.npos)
        return {};
    auto token = value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
    if (token == "true")
        return {true, true};
    if (token == "false")
        return {true, false};
    return {token == "null", {}};
}
}

using PreferenceRead = std::variant<Preference, Fault>;
// Narrow projection inside a caller-owned coherent configuration
// transaction. Missing and JSON null both mean manifest default.
[[nodiscard]] inline PreferenceRead first_party_preference(sqlite3* db, std::string plugin_id) {
    if (!detail::text_valid(plugin_id))
        return Fault{Stage::preferences, SQLITE_MISMATCH};
    auto key = "plugin.enabled:" + plugin_id;
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        db, "SELECT setting_value FROM pal_runtime_settings WHERE setting_key=?1", -1, &raw,
        nullptr);
    sqlite::Statement query(raw);
    if (code != SQLITE_OK)
        return Fault{Stage::preferences, code};
    if (code = sqlite::bind_text(raw, 1, key); code != SQLITE_OK)
        return Fault{Stage::preferences, code};
    Preference result{transfer::move(plugin_id), {}};
    code = sqlite3_step(raw);
    if (code == SQLITE_ROW) {
        auto value = sqlite::column_text(raw, 0);
        if (!value.valid || !value.value)
            return Fault{Stage::preferences, SQLITE_MISMATCH};
        auto setting = detail::boolean_text(*value.value);
        if (!setting.valid)
            return Fault{Stage::preferences, SQLITE_MISMATCH};
        if (setting.enabled)
            result.enabled.emplace(*setting.enabled);
        code = sqlite3_step(raw);
    }
    if (code != SQLITE_DONE)
        return Fault{Stage::preferences, code};
    if (code = sqlite3_finalize(query.release()); code != SQLITE_OK)
        return Fault{Stage::preferences, code};
    return result;
}

// One fresh read transaction after an ambiguous COMMIT. Never infer
// the historical outcome of that write from the current preference.
[[nodiscard]] inline PreferenceRead observe_first_party(std::string path, std::string plugin_id) {
    if (path.empty() || path.find('\0') != path.npos)
        return Fault{Stage::open, SQLITE_MISUSE};
    sqlite3* raw = nullptr;
    int rc =
        sqlite3_open_v2(path.c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database db(raw);
    if (rc != SQLITE_OK)
        return Fault{Stage::open, rc};
    if (rc = sqlite3_busy_timeout(raw, 5000); rc != SQLITE_OK)
        return Fault{Stage::begin, rc};
    auto read = first_party_preference(raw, transfer::move(plugin_id));
    auto* closing = db.release();
    if (rc = sqlite3_close(closing); rc != SQLITE_OK) {
        sqlite3_close_v2(closing);
        return Fault{Stage::close, rc};
    }
    return read;
}
// Reuse the same read projection inside the caller-owned SQLite snapshot.
[[nodiscard]] inline Read read_snapshot(sqlite3* raw, bool observe_retained) {
    Snapshot result;
    bool settings = false;
    if (auto fault = detail::rows(
            raw,
            "SELECT name,type FROM sqlite_schema WHERE name IN ('pal_runtime_settings','plugin_bundles')",
            Stage::schema, [target = &result, seen = &settings](sqlite3_stmt* statement) {
                auto name = sqlite::column_text(statement, 0),
                     type = sqlite::column_text(statement, 1);
                if (!name.valid || !name.value || !type.valid || type.value != "table")
                    return false;
                if (*name.value == "pal_runtime_settings" && !*seen) {
                    *seen = true;
                    return true;
                }
                if (*name.value == "plugin_bundles" && !target->bundle_table_present) {
                    target->bundle_table_present = true;
                    return true;
                }
                return false;
            }))
        return *fault;
    if (!settings)
        return Fault{Stage::schema, SQLITE_SCHEMA};
    if (auto fault = detail::rows(
            raw,
            "SELECT setting_key,setting_value FROM pal_runtime_settings WHERE substr(setting_key,1,15)='plugin.enabled:' ORDER BY setting_key COLLATE BINARY",
            Stage::preferences, [target = &result](sqlite3_stmt* statement) {
                auto key = sqlite::column_text(statement, 0),
                     value = sqlite::column_text(statement, 1);
                if (!key.valid || !key.value || !value.valid || !value.value)
                    return false;
                auto id = key.value->substr(15);
                if (!detail::text_valid(id) ||
                    (!target->preferences.empty() && target->preferences.back().id >= id))
                    return false;
                auto setting = detail::boolean_text(*value.value);
                if (!setting.valid)
                    return false;
                target->preferences.push_back({transfer::move(id), setting.enabled});
                return true;
            }))
        return *fault;
    if (observe_retained) {
        // Only project the boolean preference; the opaque retained config
        // may contain confidential provider settings and is not an input.
        if (auto fault = detail::rows(
                raw,
                "SELECT setting_key,json_type(setting_value),json_type(setting_value,'$.enabled'),"
                "(SELECT count(*) FROM json_each(setting_value) WHERE key='enabled') "
                "FROM pal_runtime_settings WHERE substr(setting_key,1,16)='plugin.retained:' ORDER BY setting_key COLLATE BINARY",
                Stage::retained, [target = &result](sqlite3_stmt* statement) {
                    auto key = sqlite::column_text(statement, 0),
                         object = sqlite::column_text(statement, 1),
                         enabled = sqlite::column_text(statement, 2);
                    if (!key.valid || !key.value || !object.valid || !enabled.valid)
                        return false;
                    auto id = key.value->substr(16);
                    if (!detail::text_valid(id) ||
                        (!target->retained.empty() && target->retained.back().id >= id))
                        return false;
                    if (object.value == "null")
                        return true;
                    if (object.value != "object" ||
                        (enabled.value != "true" && enabled.value != "false") ||
                        sqlite3_column_int64(statement, 3) != 1)
                        return false;
                    target->retained.push_back({transfer::move(id), enabled.value == "true"});
                    return true;
                }))
            return *fault;
    }
    if (result.bundle_table_present) {
        if (auto fault = detail::rows(
                raw,
                "SELECT plugin_id,version,enabled FROM plugin_bundles ORDER BY plugin_id COLLATE BINARY",
                Stage::bundles, [target = &result](sqlite3_stmt* statement) {
                    auto id = sqlite::column_text(statement, 0),
                         version = sqlite::column_text(statement, 1);
                    if (!id.valid || !id.value || !version.valid || !version.value ||
                        !detail::text_valid(*id.value) || !detail::text_valid(*version.value) ||
                        (!target->bundles.empty() && target->bundles.back().id >= *id.value) ||
                        sqlite3_column_type(statement, 2) != SQLITE_INTEGER)
                        return false;
                    auto enabled = sqlite3_column_int64(statement, 2);
                    if (enabled != 0 && enabled != 1)
                        return false;
                    target->bundles.push_back({std::exchange(*id.value, {}),
                                               std::exchange(*version.value, {}), enabled != 0});
                    return true;
                }))
            return *fault;
    }
    return result;
}
[[nodiscard]] inline Read read(std::string path, bool observe_retained) {
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return Fault{Stage::open, code};
    if (code = sqlite3_busy_timeout(raw, 5000); code != SQLITE_OK)
        return Fault{Stage::begin, code};
    if (code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return Fault{Stage::begin, code};
    auto result = read_snapshot(raw, observe_retained);
    if (std::holds_alternative<Fault>(result))
        return result;
    if (code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return Fault{Stage::commit, code};
    auto* closing = db.release();
    if (code = sqlite3_close(closing); code != SQLITE_OK) {
        sqlite3_close_v2(closing);
        return Fault{Stage::close, code};
    }
    return result;
}
[[nodiscard]] inline Read read(std::string path) {
    return read(transfer::move(path), false);
}

}
