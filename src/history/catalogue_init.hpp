#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "catalogue_schema.hpp"
#include "../persistence/io.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <algorithm>
#include <variant>

namespace pal::native_v1::memory::catalogue {
enum class Stage {
    complete,
    root,
    directory,
    open,
    journal,
    transaction,
    schema,
    head,
    commit,
    cleanup
};
enum class Extent { not_applied, committed, unknown };
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent extent = Extent::not_applied;
    bool wal = false;
    std::optional<std::string> head;
};
namespace detail {
using persistence::Descriptor;
inline bool identifier(std::string_view value) {
    return !value.empty() && value.size() <= 255 && std::ranges::all_of(value, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '-';
    });
}
inline int exec(sqlite3* db, char const* sql) noexcept {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
}
inline int wal_mode(sqlite3* db) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, "PRAGMA journal_mode=WAL", -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code != SQLITE_ROW)
        return code == SQLITE_DONE ? SQLITE_ERROR : code;
    auto mode = sqlite::column_text(raw, 0);
    if (!mode.valid || mode.value != "wal")
        return SQLITE_ERROR;
    code = sqlite3_step(raw);
    return code == SQLITE_DONE ? SQLITE_OK : code;
}
// Compile every promised catalogue column set, rather than treating
// IF NOT EXISTS on an incompatible pre-existing table as admission.
inline int verify_schema(sqlite3* db) {
    constexpr char const* shapes[] = {
        "SELECT generation_id,created_at,published_at,retired_at,collected FROM generations LIMIT 0",
        "SELECT singleton,generation_id FROM memory_head LIMIT 0",
        "SELECT generation_id,provider_id,profile_json FROM generation_bindings LIMIT 0",
        "SELECT workflow_id,generation_id,released,created_at FROM workflow_pins LIMIT 0",
        "SELECT workflow_id FROM workflow_memory_owners LIMIT 0",
        "SELECT document_id,deleted_at FROM deleted_memories LIMIT 0",
        "SELECT document_id,content_revision,document_json,successors_json,reason,archived_at FROM archive_records LIMIT 0",
        "SELECT document_id,body FROM archive_fts LIMIT 0",
        "SELECT run_id,slot,status,source_generation,config_json,report_json,created_at,updated_at FROM dreaming_runs LIMIT 0",
        "SELECT fingerprint,refs_json,result_json,review_json,created_at FROM dreaming_batches LIMIT 0",
        "SELECT key,value FROM memory_settings LIMIT 0",
        "SELECT document_id,fingerprint,neighbors_json FROM dreaming_neighbors LIMIT 0",
        "SELECT left_ref,right_ref,scope,fingerprint FROM dreaming_pairs LIMIT 0",
    };
    sqlite3_stmt* meta = nullptr;
    auto status = sqlite3_prepare_v2(
        db,
        "SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN "
        "('generations','memory_head','generation_bindings','workflow_pins','workflow_memory_owners','deleted_memories','archive_records','archive_fts',"
        "'dreaming_runs','dreaming_batches','memory_settings','dreaming_neighbors','dreaming_pairs')",
        -1, &meta, nullptr);
    sqlite::Statement metadata(meta);
    if (status != SQLITE_OK)
        return status;
    if (status = sqlite3_step(meta); status != SQLITE_ROW)
        return status;
    if (sqlite3_column_type(meta, 0) != SQLITE_INTEGER || sqlite3_column_int64(meta, 0) != 13)
        return SQLITE_CORRUPT;
    if (status = sqlite3_step(meta); status != SQLITE_DONE)
        return status;
    metadata.reset();
    meta = nullptr;
    status = sqlite3_prepare_v2(
        db, "SELECT sql FROM sqlite_master WHERE type='table' AND name='archive_fts'", -1, &meta,
        nullptr);
    metadata.reset(meta);
    if (status != SQLITE_OK)
        return status;
    if (status = sqlite3_step(meta); status != SQLITE_ROW)
        return status;
    auto declaration = sqlite::column_text(meta, 0);
    if (!declaration.valid || !declaration.value ||
        sqlite3_strlike("CREATE VIRTUAL TABLE%USING fts5(%", declaration.value->c_str(), 0) != 0)
        return SQLITE_CORRUPT;
    if (status = sqlite3_step(meta); status != SQLITE_DONE)
        return status;
    metadata.reset();
    for (auto sql : shapes) {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
        sqlite::Statement stmt(raw);
        if (code != SQLITE_OK)
            return code;
    }
    return SQLITE_OK;
}
inline std::variant<int, sqlite3_int64> missing_bindings(sqlite3* db) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        db,
        "SELECT count(*) FROM generations g WHERE g.published_at IS NOT NULL AND "
        "NOT EXISTS(SELECT 1 FROM generation_bindings b WHERE b.generation_id=g.generation_id)",
        -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code != SQLITE_ROW)
        return code;
    if (sqlite3_column_type(raw, 0) != SQLITE_INTEGER)
        return SQLITE_CORRUPT;
    auto count = sqlite3_column_int64(raw, 0);
    if (code = sqlite3_step(raw); code != SQLITE_DONE)
        return code;
    return count;
}
inline int backfill(sqlite3* db) {
    auto missing = missing_bindings(db);
    if (auto* error = std::get_if<int>(&missing))
        return *error;
    auto count = std::get<sqlite3_int64>(missing);
    auto before = sqlite3_total_changes(db);
    if (count < 0 || count > std::numeric_limits<int>::max() - before)
        return SQLITE_TOOBIG;
    if (!count)
        return SQLITE_OK;
    auto code = exec(db, binding_backfill);
    if (code != SQLITE_OK)
        return code;
    if (sqlite3_total_changes(db) != before + count)
        return SQLITE_CORRUPT;
    auto remaining = missing_bindings(db);
    if (auto* error = std::get_if<int>(&remaining))
        return *error;
    return std::get<sqlite3_int64>(remaining) == 0 ? SQLITE_OK : SQLITE_CORRUPT;
}
inline std::variant<std::optional<std::string>, int> observed_head(sqlite3* db) {
    constexpr char query[] =
        "SELECT h.singleton,h.generation_id,g.generation_id,g.published_at,g.retired_at,g.collected,b.provider_id "
        "FROM memory_head h LEFT JOIN generations g ON h.generation_id=g.generation_id "
        "LEFT JOIN generation_bindings b ON h.generation_id=b.generation_id";
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, query, -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code == SQLITE_DONE) {
        stmt.reset();
        raw = nullptr;
        code = sqlite3_prepare_v2(db, "SELECT 1 FROM memory_settings WHERE key='frozen_generation'",
                                  -1, &raw, nullptr);
        stmt.reset(raw);
        if (code != SQLITE_OK)
            return code;
        code = sqlite3_step(raw);
        if (code == SQLITE_DONE)
            return std::optional<std::string>{};
        return code == SQLITE_ROW ? SQLITE_CORRUPT : code;
    }
    if (code != SQLITE_ROW)
        return code;
    auto id = sqlite::column_text(raw, 1), registered = sqlite::column_text(raw, 2),
         published = sqlite::column_text(raw, 3), retired = sqlite::column_text(raw, 4),
         provider = sqlite::column_text(raw, 6);
    if (sqlite3_column_type(raw, 0) != SQLITE_INTEGER || sqlite3_column_int64(raw, 0) != 1 ||
        !id.valid || !id.value || !identifier(*id.value) || !registered.valid ||
        registered.value != id.value || !published.valid || !published.value ||
        published.value->empty() || !retired.valid || (retired.value && !retired.value->empty()) ||
        sqlite3_column_type(raw, 5) != SQLITE_INTEGER || sqlite3_column_int64(raw, 5) != 0 ||
        !provider.valid || !provider.value || provider.value->empty())
        return SQLITE_CORRUPT;
    if (code = sqlite3_step(raw); code != SQLITE_DONE)
        return code == SQLITE_ROW ? SQLITE_CORRUPT : code;
    return transfer::move(id).value;
}
}
inline Receipt initialize(std::string root) {
    using namespace detail;
    struct Transaction {
        Receipt result;
        Descriptor base, memory;
        sqlite::Database db;
        Receipt finish(Stage stage, int system, int sqlite_code, bool committing) {
            result.stage = stage;
            result.system = system;
            result.sqlite = sqlite_code;
            if (db && stage != Stage::complete) {
                if (sqlite3_get_autocommit(db.get())) {
                    if (committing)
                        result.extent = Extent::unknown;
                } else if (auto error = exec(db.get(), "ROLLBACK"); error != SQLITE_OK) {
                    result.extent = Extent::unknown;
                    result.cleanup = error;
                }
            }
            if (db) {
                auto* raw = db.release();
                if (auto error = sqlite3_close(raw); error != SQLITE_OK) {
                    sqlite3_close_v2(raw);
                    if (!result.cleanup)
                        result.cleanup = error;
                }
            }
            if (auto error = memory.close(); error && !result.cleanup)
                result.cleanup = error;
            if (auto error = base.close(); error && !result.cleanup)
                result.cleanup = error;
            if (result.cleanup && result.stage == Stage::complete)
                result.stage = Stage::cleanup;
            return std::exchange(result, {});
        }
        Receipt finish(Stage stage, int system) {
            return finish(transfer::move(stage), system, 0, false);
        }

        Receipt finish(Stage stage, int system, int sqlite_code) {
            return finish(transfer::move(stage), system, sqlite_code, false);
        }

    } tx;
    if (root.empty() || root.find('\0') != root.npos)
        return tx.finish(Stage::root, EINVAL);
    tx.base.reset(Descriptor(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
    if (!tx.base.valid())
        return tx.finish(Stage::root, errno);
    auto directory = persistence::open_child(tx.base.get(), "memory", true);
    if (!directory.failure.ok() || !directory.value.valid())
        return tx.finish(Stage::directory, directory.failure.system);
    tx.memory.reset(transfer::move(directory).value);
    struct stat present{};
    if (::fstatat(tx.memory.get(), "archive.sqlite3", &present, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(present.st_mode))
            return tx.finish(Stage::open, EINVAL);
    } else if (errno != ENOENT)
        return tx.finish(Stage::open, errno);
    sqlite3* raw = nullptr;
    constexpr int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX
#ifdef SQLITE_OPEN_NOFOLLOW
                          | SQLITE_OPEN_NOFOLLOW
#endif
        ;
    auto code = sqlite3_open_v2((root + "/memory/archive.sqlite3").c_str(), &raw, flags, nullptr);
    tx.db.reset(raw);
    if (code != SQLITE_OK)
        return tx.finish(Stage::open, 0, code);
    if (code = sqlite3_busy_timeout(raw, 0); code != SQLITE_OK)
        return tx.finish(Stage::journal, 0, code);
    if (code = wal_mode(raw); code != SQLITE_OK)
        return tx.finish(Stage::journal, 0, code);
    tx.result.wal = true;
    if (code = exec(raw, "PRAGMA foreign_keys=ON; BEGIN IMMEDIATE;"); code != SQLITE_OK)
        return tx.finish(Stage::transaction, 0, code);
    if (code = exec(raw, schema); code != SQLITE_OK)
        return tx.finish(Stage::schema, 0, code);
    if (code = verify_schema(raw); code != SQLITE_OK)
        return tx.finish(Stage::schema, 0, code);
    if (code = backfill(raw); code != SQLITE_OK)
        return tx.finish(Stage::schema, 0, code);
    auto head = observed_head(raw);
    if (auto* error = std::get_if<int>(&head))
        return tx.finish(Stage::head, 0, *error);
    if (code = exec(raw, "COMMIT"); code != SQLITE_OK)
        return tx.finish(Stage::commit, 0, code, true);
    tx.result.extent = Extent::committed;
    auto generation = std::get<std::optional<std::string>>(transfer::move(head));
    if (generation)
        tx.result.head.emplace(*transfer::move(generation));
    return tx.finish(Stage::complete, 0, 0, false);
}
}
