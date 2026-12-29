#pragma once
#include "repository_values.hpp"
#include "pal_native/transfer.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include "pal_native/text_trim.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <type_traits>
#include <utility>

namespace pal::native_v1::identity {
namespace storage_detail {
inline constexpr char select_persona[] =
    "SELECT persona_id,display_name,language,vibe,tone,core_policy FROM pal_personas WHERE persona_id='default'";
inline constexpr char select_preferences[] =
    "SELECT preference_id,style_preference,timezone,preferences_blob FROM user_preferences WHERE preference_id='default'";
inline constexpr char upsert_persona[] =
    "INSERT INTO pal_personas(persona_id,display_name,language,vibe,tone,core_policy,created_at,updated_at) VALUES(?1,?2,?3,?4,?5,?6,?7,?7) "
    "ON CONFLICT(persona_id) DO UPDATE SET display_name=excluded.display_name,language=excluded.language,vibe=excluded.vibe,tone=excluded.tone,"
    "core_policy=excluded.core_policy,updated_at=excluded.updated_at";
inline constexpr char upsert_preferences[] =
    "INSERT INTO user_preferences(preference_id,style_preference,timezone,preferences_blob,created_at,updated_at) VALUES(?1,?2,?3,?4,?5,?5) "
    "ON CONFLICT(preference_id) DO UPDATE SET style_preference=excluded.style_preference,timezone=excluded.timezone,"
    "preferences_blob=excluded.preferences_blob,updated_at=excluded.updated_at";
inline constexpr char default_language[] =
    "Default to the user's language. Use English only when the user asks or the task context clearly requires it.";
inline constexpr char default_vibe[] = "thoughtful, direct, warm, humorous, non-preachy.";
inline constexpr char default_style[] =
    "Be concise. Do not repeat or over-explain. Prioritize specific situations over generalities. Adapt based on user corrections. Go deep on design discussions.";
inline constexpr char default_policy[] =
    R"(["Never fabricate facts, memory, or runtime state.","If completion is uncertain, treat it as unconfirmed.","Verify before claiming success or repeating an action."])";
inline StorageReply failure(int code) noexcept {
    constexpr auto extent = StorageExtent::not_applied;
    auto primary = code & 0xff;
    return {primary == SQLITE_BUSY || primary == SQLITE_LOCKED ? StorageCode::busy
                                                               : StorageCode::storage,
            code, 0, extent};
}
inline bool blank(std::optional<std::string> value) {
    return !value || text::strip(*transfer::move(value)).empty();
}
inline std::optional<bool> empty_policy(std::optional<std::string> raw) {
    if (!raw)
        return true;
    auto value = nlohmann::json::parse(*raw, nullptr, false);
    if (value.is_null())
        return true;
    if (!value.is_array())
        return {};
    for (auto it = value.begin(); it != value.end(); ++it)
        if (!it->is_string())
            return {};
    return value.empty();
}
template <std::size_t N> struct FieldRow {
    bool valid;
    std::array<std::optional<std::string>, N> values;
};
template <std::size_t N> FieldRow<N> read_columns(sqlite3_stmt* stmt) {
    FieldRow<N> out{true, {}};
    for (std::size_t i = 0; i < N; ++i) {
        auto field = sqlite::column_text(stmt, static_cast<int>(i));
        if (!field.valid)
            return {false, {}};
        if (field.value)
            out.values[i].emplace(*transfer::move(field).value);
    }
    return out;
}
}

class Repository {
    sqlite::Database database_;
    Access access_ = Access::read_write;
    StorageReply sql_failure() const noexcept {
        return storage_detail::failure(sqlite3_extended_errcode(database_.get()));
    }
    // Every statement is confined to the cold database owner lane.
    StorageReply read_persona() {
        sqlite3_stmt* raw = nullptr;
        auto code =
            sqlite3_prepare_v2(database_.get(), storage_detail::select_persona, -1, &raw, nullptr);
        sqlite::Statement stmt(raw);
        if (code != SQLITE_OK)
            return sql_failure();
        code = sqlite3_step(stmt.get());
        if (code == SQLITE_DONE)
            return {};
        if (code != SQLITE_ROW)
            return sql_failure();
        auto row = storage_detail::read_columns<6>(stmt.get());
        if (!row.valid || !row.values[0] || !row.values[1] || !row.values[2])
            return {StorageCode::invalid};
        StorageReply result;
        result.rows.persona.emplace(
            PersonaRow{std::exchange(*row.values[0], {}), std::exchange(*row.values[1], {}),
                       std::exchange(*row.values[2], {}), std::exchange(row.values[3], {}),
                       std::exchange(row.values[4], {}), std::exchange(row.values[5], {})});
        return result;
    }
    StorageReply read_preferences() {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(database_.get(), storage_detail::select_preferences, -1,
                                       &raw, nullptr);
        sqlite::Statement stmt(raw);
        if (code != SQLITE_OK)
            return sql_failure();
        code = sqlite3_step(stmt.get());
        if (code == SQLITE_DONE)
            return {};
        if (code != SQLITE_ROW)
            return sql_failure();
        auto row = storage_detail::read_columns<4>(stmt.get());
        if (!row.valid || !row.values[0])
            return {StorageCode::invalid};
        StorageReply result;
        result.rows.preferences.emplace(
            PreferenceRow{std::exchange(*row.values[0], {}), std::exchange(row.values[1], {}),
                          std::exchange(row.values[2], {}), std::exchange(row.values[3], {})});
        return result;
    }
    template <std::size_t N>
    StorageReply write_row(char const* sql,
                           std::array<std::optional<std::string_view>, N> columns) {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(database_.get(), sql, -1, &raw, nullptr);
        sqlite::Statement stmt(raw);
        if (code != SQLITE_OK)
            return sql_failure();
        for (std::size_t i = 0; i < N; ++i) {
            code = sqlite::bind_optional(stmt.get(), static_cast<int>(i + 1), columns[i]);
            if (code != SQLITE_OK)
                return storage_detail::failure(code);
        }
        return sqlite3_step(stmt.get()) == SQLITE_DONE ? StorageReply{} : sql_failure();
    }
    StorageReply put_persona(PersonaRow row, std::string timestamp) {
        return write_row<7>(
            storage_detail::upsert_persona,
            {row.id, row.name, row.language, row.vibe, row.tone, row.policy_json, timestamp});
    }
    StorageReply put_preferences(PreferenceRow row, std::string timestamp) {
        return write_row<5>(storage_detail::upsert_preferences,
                            {row.id, row.style, row.timezone, row.preferences_json, timestamp});
    }
    StorageReply rollback(StorageReply cause) noexcept {
        return rollback(transfer::move(cause), false);
    }
    StorageReply rollback(StorageReply cause, bool commit_attempted) noexcept {
        if (sqlite3_get_autocommit(database_.get())) {
            if (commit_attempted)
                cause.extent = StorageExtent::unknown;
            return cause;
        }
        if (sqlite3_exec(database_.get(), "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK)
            return cause;
        cause.cleanup_code = sqlite3_extended_errcode(database_.get());
        cause.extent = StorageExtent::unknown;
        database_.reset();
        return cause;
    }
    StorageReply finish(StorageReply value, bool write) noexcept {
        if (sqlite3_exec(database_.get(), "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
            return rollback(sql_failure(), write);
        if (write)
            value.extent = StorageExtent::committed;
        return value;
    }
    StorageReply begin(bool write) noexcept {
        if (!database_)
            return {StorageCode::unavailable};
        if (write && access_ == Access::read_only)
            return {StorageCode::invalid};
        return sqlite3_exec(database_.get(), write ? "BEGIN IMMEDIATE" : "BEGIN", nullptr, nullptr,
                            nullptr) == SQLITE_OK
                   ? StorageReply{}
                   : sql_failure();
    }

  public:
    [[nodiscard]] StorageReply configure(std::string path) {
        return configure(transfer::move(path), Access::read_write);
    }
    [[nodiscard]] StorageReply configure(std::string path, Access access) {
        if (path.empty() || path.find('\0') != std::string::npos || database_)
            return {StorageCode::invalid};
        sqlite3* raw = nullptr;
        auto code = sqlite3_open_v2(
            path.c_str(), &raw,
            (access == Access::read_only ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE) |
                SQLITE_OPEN_NOMUTEX,
            nullptr);
        sqlite::Database candidate(raw);
        if (code != SQLITE_OK)
            return storage_detail::failure(code);
        // The independent read-only resident runs on its owning loop.
        // A contended operator edit must report busy rather than sleep there.
        if ((code = sqlite3_busy_timeout(candidate.get(),
                                         access == Access::read_only ? 0 : 5000)) != SQLITE_OK)
            return storage_detail::failure(code);
        std::array statements{storage_detail::select_persona, storage_detail::select_preferences,
                              storage_detail::upsert_persona, storage_detail::upsert_preferences};
        auto count = access == Access::read_only ? 2u : statements.size();
        for (std::size_t i = 0; i < count; ++i) {
            auto sql = statements[i];
            sqlite3_stmt* test = nullptr;
            code = sqlite3_prepare_v2(candidate.get(), sql, -1, &test, nullptr);
            sqlite::Statement statement(test);
            if (code != SQLITE_OK)
                return storage_detail::failure(sqlite3_extended_errcode(candidate.get()));
        }
        database_.reset(candidate.release());
        access_ = access;
        return {};
    }
    [[nodiscard]] ArchiveTimezoneRead read_archive_timezone() {
        if (!database_)
            return {{StorageCode::unavailable}, {}};
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(
            database_.get(), "SELECT timezone FROM user_preferences WHERE preference_id='default'",
            -1, &raw, nullptr);
        sqlite::Statement stmt(raw);
        if (code != SQLITE_OK)
            return {sql_failure(), {}};
        code = sqlite3_step(stmt.get());
        if (code == SQLITE_DONE)
            return {};
        if (code != SQLITE_ROW)
            return {sql_failure(), {}};
        auto field = sqlite::column_text(stmt.get(), 0);
        if (!field.valid)
            return {{StorageCode::invalid}, {}};
        ArchiveTimezoneRead result;
        if (field.value)
            result.timezone.emplace(*transfer::move(field).value);
        return result;
    }
    [[nodiscard]] StorageReply read() {
        auto started = begin(false);
        if (!started)
            return started;
        auto persona = read_persona();
        if (!persona)
            return rollback(transfer::move(persona));
        auto prefs = read_preferences();
        if (!prefs)
            return rollback(transfer::move(prefs));
        if (prefs.rows.preferences)
            persona.rows.preferences.emplace(*transfer::move(prefs).rows.preferences);
        return finish(transfer::move(persona), false);
    }
    [[nodiscard]] StorageReply defaults(EnsureDefaults value) {
        using namespace storage_detail;
        if (value.timestamp.empty())
            return {StorageCode::invalid};
        auto started = begin(true);
        if (!started)
            return started;
        auto snapshot = read_persona();
        if (!snapshot)
            return rollback(transfer::move(snapshot));
        auto prefs = read_preferences();
        if (!prefs)
            return rollback(transfer::move(prefs));

        bool changed = !snapshot.rows.persona;
        auto persona = snapshot.rows.persona ? *transfer::move(snapshot).rows.persona
                                             : PersonaRow{"default",          "Pal",
                                                          default_language,   default_vibe,
                                                          "direct, humorous", default_policy};
        auto name = text::strip(persona.name), language = text::strip(persona.language);
        if (name.empty() || name == "pal") {
            persona.name.assign("Pal");
            changed = true;
        }
        if (language.empty() || language == "en") {
            persona.language.assign(default_language);
            changed = true;
        }
        if (blank(persona.vibe)) {
            persona.vibe.emplace(default_vibe);
            changed = true;
        }
        if (blank(persona.tone)) {
            persona.tone.emplace("direct, humorous");
            changed = true;
        }
        auto missing_policy = empty_policy(persona.policy_json);
        if (!missing_policy)
            return rollback({StorageCode::invalid});
        if (*missing_policy) {
            persona.policy_json.emplace(default_policy);
            changed = true;
        }
        if (changed) {
            auto written = put_persona(transfer::move(persona), value.timestamp);
            if (!written)
                return rollback(transfer::move(written));
        }
        changed = !prefs.rows.preferences;
        auto preferences = prefs.rows.preferences
                               ? *transfer::move(prefs).rows.preferences
                               : PreferenceRow{"default", default_style, "Asia/Shanghai", "{}"};
        if (blank(preferences.style)) {
            preferences.style.emplace(default_style);
            changed = true;
        }
        if (blank(preferences.timezone)) {
            preferences.timezone.emplace("Asia/Shanghai");
            changed = true;
        }
        if (changed) {
            auto written =
                put_preferences(transfer::move(preferences), transfer::move(value).timestamp);
            if (!written)
                return rollback(transfer::move(written));
        }
        return finish({}, true);
    }
    [[nodiscard]] StorageReply timezone(UpdateTimezone value) {
        if (value.timestamp.empty())
            return {StorageCode::invalid};
        auto started = begin(true);
        if (!started)
            return started;
        auto snapshot = read_preferences();
        if (!snapshot)
            return rollback(transfer::move(snapshot));
        auto row = snapshot.rows.preferences ? *transfer::move(snapshot).rows.preferences
                                             : PreferenceRow{"default", {}, {}, "{}"};
        if (value.timezone)
            row.timezone.emplace(std::exchange(*value.timezone, {}));
        if (!row.preferences_json || text::strip(*row.preferences_json) == "null")
            row.preferences_json.emplace("{}");
        auto written = put_preferences(transfer::move(row), transfer::move(value).timestamp);
        return written ? finish({}, true) : rollback(transfer::move(written));
    }
    [[nodiscard]] StorageReply apply(StorageCommand command) {
        return std::visit(
            [this](auto value) -> StorageReply {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, ReadIdentity>)
                    return read();
                else if constexpr (std::is_same_v<T, EnsureDefaults>)
                    return defaults(transfer::move(value));
                else
                    return timezone(transfer::move(value));
            },
            transfer::move(command));
    }
};
}
