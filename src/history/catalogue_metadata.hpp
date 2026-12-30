#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "catalogue_init.hpp"
#include <map>

namespace pal::native_v1::memory::metadata {
enum class Query : unsigned { head, frozen, retired, published, provider, profile, indexing };
enum class Stage { complete, input, open, begin, read, profile, write, verify, commit, cleanup };
enum class Extent { not_applied, committed, unknown };
using Profile = std::map<std::string, std::optional<std::string>, std::less<>>;
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent extent = Extent::not_applied;
    bool present = false, flag = false;
    std::string generation, provider;
    Profile profile;
};
namespace detail {
using persistence::Descriptor;
using catalogue::detail::exec;
inline bool text(std::string_view value) noexcept {
    return value.find('\0') == value.npos;
}
struct Connection {
    Descriptor root, directory;
    sqlite::Database db;
    int system = 0, code = 0;
    bool open(std::string path, bool writable) {
        root.reset(Descriptor(::pal::native_v1::posix::open_file(
            path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!root.valid()) {
            system = errno;
            return false;
        }
        directory.reset(Descriptor(::pal::native_v1::posix::open_at(
            root.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!directory.valid()) {
            system = errno;
            return false;
        }
        struct stat info{};
        if (::fstatat(directory.get(), "archive.sqlite3", &info, AT_SYMLINK_NOFOLLOW)) {
            system = errno;
            return false;
        }
        if (!S_ISREG(info.st_mode)) {
            system = EINVAL;
            return false;
        }
        sqlite3* raw = nullptr;
        auto flags =
            (writable ? SQLITE_OPEN_READWRITE : SQLITE_OPEN_READONLY) | SQLITE_OPEN_NOMUTEX;
#ifdef SQLITE_OPEN_NOFOLLOW
        flags |= SQLITE_OPEN_NOFOLLOW;
#endif
        code = sqlite3_open_v2((path + "/memory/archive.sqlite3").c_str(), &raw, flags, nullptr);
        db.reset(raw);
        // WAL open/admission may contend with a concurrent catalogue writer
        // or recovery. Bound the cold storage seam's admission wait. The write
        // owners disable the wait once BEGIN IMMEDIATE succeeds.
        if (code == SQLITE_OK)
            code = sqlite3_busy_timeout(raw, 250);
        if (code == SQLITE_OK)
            code = exec(raw, writable ? "PRAGMA foreign_keys=ON" : "PRAGMA query_only=ON");
        return code == SQLITE_OK;
    }
    Receipt finish(Receipt receipt, Stage stage, int sqlite_error, bool committing) noexcept {
        receipt.stage = stage;
        receipt.system = system;
        receipt.sqlite = sqlite_error;
        if (db) {
            if (!sqlite3_get_autocommit(db.get())) {
                auto error = exec(db.get(), "ROLLBACK");
                if (error != SQLITE_OK) {
                    receipt.cleanup = error;
                    if (committing)
                        receipt.extent = Extent::unknown;
                }
            } else if (committing && stage != Stage::complete)
                receipt.extent = Extent::unknown;
            auto* raw = db.release();
            if (auto error = sqlite3_close(raw); error != SQLITE_OK) {
                sqlite3_close_v2(raw);
                if (!receipt.cleanup)
                    receipt.cleanup = error;
            }
        }
        if (auto error = directory.close(); error && !receipt.cleanup)
            receipt.cleanup = error;
        if (auto error = root.close(); error && !receipt.cleanup)
            receipt.cleanup = error;
        if (receipt.cleanup && stage == Stage::complete)
            receipt.stage = Stage::cleanup;
        return receipt;
    }
    Receipt finish(Receipt receipt, Stage stage, int sqlite_error) noexcept {
        return finish(transfer::move(receipt), transfer::move(stage), sqlite_error, false);
    }
};
inline std::variant<sqlite::Statement, int> statement(sqlite3* db, char const* query,
                                                      std::optional<std::string> value) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, query, -1, &raw, nullptr);
    sqlite::Statement result(raw);
    if (code != SQLITE_OK)
        return code;
    if (value) {
        if (code = sqlite::bind_text(raw, 1, *value); code != SQLITE_OK)
            return code;
    }
    return result;
}
inline std::variant<sqlite::Statement, int> statement(sqlite3* db, char const* query) {
    return statement(db, query, {});
}

inline int done(sqlite3_stmt* stmt) noexcept {
    auto code = sqlite3_step(stmt);
    return code == SQLITE_DONE ? SQLITE_OK : code == SQLITE_ROW ? SQLITE_CORRUPT : code;
}
inline std::variant<Profile, int> parse_profile(sqlite3* db, std::string json) {
    auto valid = statement(db, "SELECT CASE WHEN json_valid(?1) THEN json_type(?1) END", json);
    if (auto* code = std::get_if<int>(&valid))
        return *code;
    auto check = std::get<sqlite::Statement>(transfer::move(valid));
    auto code = sqlite3_step(check.get());
    if (code != SQLITE_ROW)
        return code;
    auto kind = sqlite::column_text(check.get(), 0);
    if (!kind.valid || kind.value != "object")
        return SQLITE_CORRUPT;
    if (code = done(check.get()); code != SQLITE_OK)
        return code;
    check.reset();
    auto prepared = statement(db, "SELECT key,value,type FROM json_each(?1)", transfer::move(json));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    Profile result;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        auto key = sqlite::column_text(stmt.get(), 0), value = sqlite::column_text(stmt.get(), 1),
             type = sqlite::column_text(stmt.get(), 2);
        if (!key.valid || !key.value || !value.valid || !type.valid ||
            (type.value != "text" && type.value != "null") ||
            !result.emplace(std::exchange(*key.value, {}), std::exchange(value.value, {})).second)
            return SQLITE_CORRUPT;
    }
    if (code != SQLITE_DONE)
        return code;
    return result;
}
struct Binding {
    std::string provider, json;
};
inline std::variant<std::optional<Binding>, int> read_binding(sqlite3* db, std::string generation) {
    auto prepared = statement(
        db, "SELECT provider_id,profile_json FROM generation_bindings WHERE generation_id=?1",
        transfer::move(generation));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return std::optional<Binding>{};
    if (code != SQLITE_ROW)
        return code;
    auto provider = sqlite::column_text(stmt.get(), 0),
         profile = sqlite::column_text(stmt.get(), 1);
    if (!provider.valid || !provider.value || !profile.valid || !profile.value)
        return SQLITE_CORRUPT;
    if (code = done(stmt.get()); code != SQLITE_OK)
        return code;
    return std::optional<Binding>{
        {std::exchange(*provider.value, {}), std::exchange(*profile.value, {})}};
}
inline int read(sqlite3* db, Query query, std::string generation, Receipt* result) {
    char const* sql = nullptr;
    switch (query) {
    case Query::head:
        sql =
            "SELECT h.generation_id,COALESCE(b.provider_id,'sqlite_vec_l3') FROM memory_head h LEFT JOIN generation_bindings b "
            "ON b.generation_id=h.generation_id WHERE h.singleton=1";
        break;
    case Query::frozen:
        sql = "SELECT value FROM memory_settings WHERE key='frozen_generation'";
        break;
    case Query::retired:
        sql = "SELECT retired_at FROM generations WHERE generation_id=?1";
        break;
    case Query::published:
        sql = "SELECT published_at FROM generations WHERE generation_id=?1";
        break;
    case Query::provider:
        sql = "SELECT provider_id FROM generation_bindings WHERE generation_id=?1";
        break;
    case Query::profile:
        sql = "SELECT profile_json FROM generation_bindings WHERE generation_id=?1";
        break;
    case Query::indexing: {
        auto table = statement(db, "SELECT type FROM sqlite_master WHERE name='memory_swap_jobs'");
        if (auto* error = std::get_if<int>(&table))
            return *error;
        auto stmt = std::get<sqlite::Statement>(transfer::move(table));
        auto code = sqlite3_step(stmt.get());
        if (code == SQLITE_DONE)
            return SQLITE_OK;
        if (code != SQLITE_ROW)
            return code;
        auto kind = sqlite::column_text(stmt.get(), 0);
        if (!kind.valid || kind.value != "table")
            return SQLITE_CORRUPT;
        if (code = done(stmt.get()); code != SQLITE_OK)
            return code;
        sql =
            "SELECT EXISTS(SELECT 1 FROM memory_swap_jobs WHERE candidate_generation=?1 AND phase IN ('committed','indexing') "
            "AND NOT COALESCE(json_extract(state_json,'$.indexes_ready'),0))";
        break;
    }
    }
    if (!sql)
        return SQLITE_MISUSE;
    auto prepared = statement(db, sql,
                              query == Query::head || query == Query::frozen
                                  ? std::nullopt
                                  : std::optional<std::string>{generation});
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return SQLITE_OK;
    if (code != SQLITE_ROW)
        return code;
    result->present = true;
    if (query == Query::indexing) {
        if (sqlite3_column_type(stmt.get(), 0) != SQLITE_INTEGER)
            return SQLITE_CORRUPT;
        result->flag = sqlite3_column_int(stmt.get(), 0) != 0;
        return done(stmt.get());
    }
    auto value = sqlite::column_text(stmt.get(), 0);
    if (!value.valid)
        return SQLITE_CORRUPT;
    if (query == Query::head) {
        auto provider = sqlite::column_text(stmt.get(), 1);
        if (!value.value || value.value->empty() || !provider.valid || !provider.value ||
            provider.value->empty())
            return SQLITE_CORRUPT;
        result->generation.assign(std::exchange(*value.value, {}));
        result->provider.assign(std::exchange(*provider.value, {}));
    } else if (query == Query::provider) {
        if (!value.value || value.value->empty())
            return SQLITE_CORRUPT;
        result->provider.assign(std::exchange(*value.value, {}));
    } else if (query == Query::frozen) {
        if (!value.value)
            return SQLITE_CORRUPT;
        result->flag = value.value == generation;
    } else if (query == Query::retired || query == Query::published)
        result->flag = value.value && !value.value->empty();
    else {
        if (!value.value)
            return SQLITE_CORRUPT;
        auto parsed = parse_profile(db, std::exchange(*value.value, {}));
        if (auto* error = std::get_if<int>(&parsed))
            return *error;
        result->profile.merge(std::get<Profile>(parsed));
    }
    return done(stmt.get());
}
inline int update(sqlite3* db, std::string generation, std::string provider, std::string json) {
    auto prepared = statement(
        db,
        "UPDATE generation_bindings SET profile_json=?1 WHERE generation_id=?2 AND provider_id=?3 AND profile_json='{}'");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    int index = 1;
    for (auto value : {json, generation, provider})
        if (auto code = sqlite::bind_text(stmt.get(), index++, value); code != SQLITE_OK)
            return code;
    auto before = sqlite3_total_changes(db);
    if (auto code = done(stmt.get()); code != SQLITE_OK)
        return code;
    return sqlite3_total_changes(db) == before + 1 ? SQLITE_OK : SQLITE_CORRUPT;
}
}
inline Receipt query(std::string root, unsigned kind, std::string generation) {
    using namespace detail;
    Connection connection;
    Receipt result;
    if (root.empty() || !text(root) || !text(generation) ||
        kind > static_cast<unsigned>(Query::indexing))
        return connection.finish(transfer::move(result), Stage::input, SQLITE_MISUSE);
    if (!connection.open(transfer::move(root), false))
        return connection.finish(transfer::move(result), Stage::open, connection.code);
    auto code = exec(connection.db.get(), "BEGIN");
    if (code != SQLITE_OK)
        return connection.finish(transfer::move(result), Stage::begin, code);
    code = read(connection.db.get(), static_cast<Query>(kind), transfer::move(generation), &result);
    return connection.finish(transfer::move(result),
                             code == SQLITE_OK ? Stage::complete : Stage::read, code);
}
inline Receipt claim(std::string root, std::string generation, std::string provider,
                     std::string json) {
    using namespace detail;
    Connection connection;
    Receipt result;
    if (root.empty() || !text(root) || generation.empty() || !text(generation) ||
        provider.empty() || !text(provider))
        return connection.finish(transfer::move(result), Stage::input, SQLITE_MISUSE);
    if (!connection.open(transfer::move(root), true))
        return connection.finish(transfer::move(result), Stage::open, connection.code);
    auto raw = connection.db.get();
    auto code = exec(raw, "BEGIN IMMEDIATE");
    if (code != SQLITE_OK)
        return connection.finish(transfer::move(result), Stage::begin, code);
    if (code = sqlite3_busy_timeout(raw, 0); code != SQLITE_OK)
        return connection.finish(transfer::move(result), Stage::begin, code);
    auto incoming = parse_profile(raw, json);
    if (auto* error = std::get_if<int>(&incoming))
        return connection.finish(transfer::move(result), Stage::profile, *error);
    auto binding = read_binding(raw, generation);
    if (auto* error = std::get_if<int>(&binding))
        return connection.finish(transfer::move(result), Stage::read, *error);
    auto existing = std::get<std::optional<Binding>>(transfer::move(binding));
    if (!existing)
        return connection.finish(transfer::move(result), Stage::complete, 0, false);
    result.present = true;
    result.provider.assign(existing->provider);
    if (existing->provider != provider || existing->json != "{}") {
        auto current = parse_profile(raw, std::exchange(existing->json, {}));
        if (auto* error = std::get_if<int>(&current))
            return connection.finish(transfer::move(result), Stage::profile, *error);
        result.profile.merge(std::get<Profile>(current));
        return connection.finish(transfer::move(result), Stage::complete, 0, false);
    }
    if (code = update(raw, generation, provider, json); code != SQLITE_OK) {
        result.extent = Extent::unknown;
        // The transaction is still open or SQLite rolled it back; finish
        // performs the rollback and preserves a failed settlement.
        if (!sqlite3_get_autocommit(raw))
            result.extent = Extent::not_applied;
        return connection.finish(transfer::move(result), Stage::write, code, true);
    }
    auto observed = read_binding(raw, generation);
    if (auto* error = std::get_if<int>(&observed))
        return connection.finish(transfer::move(result), Stage::verify, *error, true);
    auto row = std::get<std::optional<Binding>>(transfer::move(observed));
    if (!row || row->provider != provider || row->json != json)
        return connection.finish(transfer::move(result), Stage::verify, SQLITE_CORRUPT, true);
    if (code = exec(raw, "COMMIT"); code != SQLITE_OK)
        return connection.finish(transfer::move(result), Stage::commit, code, true);
    result.extent = Extent::committed;
    result.profile.merge(std::get<Profile>(incoming));
    return connection.finish(transfer::move(result), Stage::complete, 0, false);
}
}
