#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../persistence/io.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <algorithm>
#include <variant>

namespace pal::native_v1::memory::fence {
enum class Stage {
    complete,
    root,
    catalogue,
    capture,
    generation,
    writer,
    stale,
    guard,
    guard_commit,
    clear,
    catalogue_commit,
    cleanup
};
enum class Extent { not_applied, committed, unknown };
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent guard = Extent::not_applied, catalogue = Extent::not_applied;
    std::string generation;
};
namespace detail {
using persistence::Descriptor;
struct Selection {
    std::string generation;
    bool frozen, retired;
    bool matches(Selection const* other) const noexcept {
        return generation == other->generation && frozen == other->frozen &&
               retired == other->retired;
    }
};
inline bool name(std::string_view value) {
    return !value.empty() && value.size() <= 255 && std::ranges::all_of(value, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '-' || c == '_';
    });
}
inline bool regular(int directory, char const* entry) noexcept {
    struct stat info{};
    if (::fstatat(directory, entry, &info, AT_SYMLINK_NOFOLLOW))
        return false;
    if (S_ISREG(info.st_mode))
        return true;
    errno = EINVAL;
    return false;
}
inline std::variant<sqlite::Database, int> open(std::string path) {
    sqlite3* raw = nullptr;
    constexpr int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX
#ifdef SQLITE_OPEN_NOFOLLOW
                          | SQLITE_OPEN_NOFOLLOW
#endif
        ;
    auto code = sqlite3_open_v2(path.c_str(), &raw, flags, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_busy_timeout(raw, 0); code != SQLITE_OK)
        return code;
    return db;
}
inline std::variant<Selection, int> select(sqlite3* db) {
    constexpr char query[] =
        "WITH selected AS (SELECT coalesce((SELECT value FROM memory_settings WHERE key='frozen_generation'),"
        "(SELECT generation_id FROM memory_head WHERE singleton=1)) AS generation_id) "
        "SELECT g.generation_id, EXISTS(SELECT 1 FROM memory_settings WHERE key='frozen_generation'),"
        "g.retired_at,g.collected FROM selected JOIN generations g USING(generation_id)";
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, query, -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code != SQLITE_ROW)
        return code == SQLITE_DONE ? SQLITE_NOTFOUND : code;
    auto id = sqlite::column_text(raw, 0), retired = sqlite::column_text(raw, 2);
    if (!id.valid || !id.value || !name(*id.value) || !retired.valid ||
        sqlite3_column_type(raw, 3) != SQLITE_INTEGER || sqlite3_column_int64(raw, 3) != 0)
        return SQLITE_CORRUPT;
    Selection result{std::exchange(*id.value, {}), sqlite3_column_int(raw, 1) != 0,
                     retired.value && !retired.value->empty()};
    if (code = sqlite3_step(raw); code != SQLITE_DONE)
        return code == SQLITE_ROW ? SQLITE_CORRUPT : code;
    return result;
}
inline std::variant<std::optional<bool>, int> guard_state(sqlite3* db) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        db, "SELECT type FROM sqlite_master WHERE name='memory_generation_guard'", -1, &raw,
        nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code == SQLITE_DONE)
        return std::optional<bool>{};
    if (code != SQLITE_ROW)
        return code;
    auto type = sqlite::column_text(raw, 0);
    if (!type.valid || type.value != "table")
        return SQLITE_CORRUPT;
    if (code = sqlite3_step(raw); code != SQLITE_DONE)
        return code == SQLITE_ROW ? SQLITE_CORRUPT : code;
    stmt.reset();
    raw = nullptr;
    code = sqlite3_prepare_v2(db, "SELECT writable FROM memory_generation_guard WHERE singleton=1",
                              -1, &raw, nullptr);
    stmt.reset(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code != SQLITE_ROW)
        return code == SQLITE_DONE ? SQLITE_CORRUPT : code;
    if (sqlite3_column_type(raw, 0) != SQLITE_INTEGER)
        return SQLITE_CORRUPT;
    auto writable = sqlite3_column_int64(raw, 0);
    if (writable != 0 && writable != 1)
        return SQLITE_CORRUPT;
    if (code = sqlite3_step(raw); code != SQLITE_DONE)
        return code == SQLITE_ROW ? SQLITE_CORRUPT : code;
    return std::optional<bool>{writable != 0};
}
inline int execute(sqlite3* db, char const* sql) noexcept {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
}
inline void rollback(sqlite3* db, Extent* extent, Receipt* receipt,
                     bool commit_attempted) noexcept {
    if (!db)
        return;
    if (sqlite3_get_autocommit(db)) {
        if (commit_attempted)
            *extent = Extent::unknown;
        return;
    }
    auto code = execute(db, "ROLLBACK");
    if (code != SQLITE_OK) {
        *extent = Extent::unknown;
        if (!receipt->cleanup)
            receipt->cleanup = code;
    }
}
}
// Same on-disk writer exclusion and guard-before-marker ordering as the
// portable owner. A crash between the two commits leaves the marker for
// idempotent recovery; we never clear it after an uncertain guard commit.
inline Receipt recover(std::string root) {
    using namespace detail;
    struct Transaction {
        Receipt result;
        Descriptor base, memory, generations, generation, writer;
        sqlite::Database catalog, guard;
        Receipt finish(Stage stage, int system, int sqlite_code, bool guard_commit,
                       bool catalog_commit) {
            result.stage = stage;
            result.system = system;
            result.sqlite = sqlite_code;
            if (stage != Stage::complete) {
                rollback(guard.get(), &result.guard, &result, guard_commit);
                rollback(catalog.get(), &result.catalogue, &result, catalog_commit);
            }
            guard.reset();
            catalog.reset();
            for (auto fd : {&writer, &generation, &generations, &memory, &base}) {
                auto code = fd->close();
                if (code && !result.cleanup)
                    result.cleanup = code;
            }
            if (result.cleanup && result.stage == Stage::complete)
                result.stage = Stage::cleanup;
            return std::exchange(result, {});
        }
        Receipt finish(Stage stage) {
            return finish(transfer::move(stage), 0, 0, false, false);
        }

        Receipt finish(Stage stage, int system) {
            return finish(transfer::move(stage), system, 0, false, false);
        }

        Receipt finish(Stage stage, int system, int sqlite_code) {
            return finish(transfer::move(stage), system, sqlite_code, false, false);
        }

        Receipt recover_fence(std::string root) {
            if (root.empty() || root.find('\0') != root.npos)
                return finish(Stage::root, EINVAL);
            base.reset(Descriptor(::pal::native_v1::posix::open_file(
                root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
            if (!base.valid())
                return finish(Stage::root, errno);
            memory.reset(Descriptor(::pal::native_v1::posix::open_at(
                base.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
            if (!memory.valid() || !regular(memory.get(), "archive.sqlite3"))
                return finish(Stage::catalogue, errno ? errno : EINVAL);
            auto opened = open(root + "/memory/archive.sqlite3");
            if (auto* code = std::get_if<int>(&opened))
                return finish(Stage::catalogue, 0, *code);
            {
                auto owned = std::get<sqlite::Database>(transfer::move(opened));
                catalog.reset(owned.release());
            }
            auto selected = select(catalog.get());
            if (auto* code = std::get_if<int>(&selected))
                return finish(Stage::capture, 0, *code);
            auto initial = std::get<Selection>(transfer::move(selected));
            result.generation.assign(initial.generation);
            generations.reset(Descriptor(::pal::native_v1::posix::open_at(
                memory.get(), "generations", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
            if (!generations.valid())
                return finish(Stage::generation, errno);
            generation.reset(Descriptor(
                ::pal::native_v1::posix::open_at(generations.get(), initial.generation.c_str(),
                                                 O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
            if (!generation.valid())
                return finish(Stage::generation, errno);
            writer.reset(Descriptor(::pal::native_v1::posix::open_at(
                generation.get(), "writer.lock",
                O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600)));
            struct stat lock{};
            if (!writer.valid() || ::fstat(writer.get(), &lock) || !S_ISREG(lock.st_mode))
                return finish(Stage::writer, errno ? errno : EINVAL);
            int locked;
            do {
                locked = ::flock(writer.get(), LOCK_EX | LOCK_NB);
            } while (locked && errno == EINTR);
            if (locked)
                return finish(Stage::writer, errno);
            struct stat named{};
            if (::fstatat(generation.get(), "writer.lock", &named, AT_SYMLINK_NOFOLLOW) ||
                named.st_dev != lock.st_dev || named.st_ino != lock.st_ino)
                return finish(Stage::writer, ESTALE);
            auto code = execute(catalog.get(), "BEGIN IMMEDIATE");
            if (code != SQLITE_OK)
                return finish(Stage::capture, 0, code);
            auto captured = select(catalog.get());
            if (auto* failed = std::get_if<int>(&captured))
                return finish(Stage::capture, 0, *failed);
            if (!initial.matches(&std::get<Selection>(captured)))
                return finish(Stage::stale);
            if (!initial.retired) {
                if (!regular(generation.get(), "memory.sqlite3"))
                    return finish(Stage::guard, errno ? errno : EINVAL);
                auto database =
                    open(root + "/memory/generations/" + initial.generation + "/memory.sqlite3");
                if (auto* failed = std::get_if<int>(&database))
                    return finish(Stage::guard, 0, *failed);
                {
                    auto owned = std::get<sqlite::Database>(transfer::move(database));
                    guard.reset(owned.release());
                }
                if (code = execute(guard.get(), "BEGIN IMMEDIATE"); code != SQLITE_OK)
                    return finish(Stage::guard, 0, code);
                auto observed = guard_state(guard.get());
                if (auto* failed = std::get_if<int>(&observed))
                    return finish(Stage::guard, 0, *failed);
                auto writable = std::get<std::optional<bool>>(observed);
                bool change = writable && !*writable;
                if (change) {
                    auto before = sqlite3_total_changes(guard.get());
                    if (code = execute(
                            guard.get(),
                            "UPDATE memory_generation_guard SET writable=1 WHERE singleton=1");
                        code != SQLITE_OK)
                        return finish(Stage::guard, 0, code);
                    if (sqlite3_changes(guard.get()) != 1 ||
                        sqlite3_total_changes(guard.get()) != before + 1)
                        return finish(Stage::guard, 0, SQLITE_CORRUPT);
                    auto updated = guard_state(guard.get());
                    if (auto* failed = std::get_if<int>(&updated))
                        return finish(Stage::guard, 0, *failed);
                    if (std::get<std::optional<bool>>(updated) != true)
                        return finish(Stage::guard, 0, SQLITE_CORRUPT);
                }
                if (code = execute(guard.get(), "COMMIT"); code != SQLITE_OK)
                    return finish(Stage::guard_commit, 0, code, change, false);
                if (change)
                    result.guard = Extent::committed;
                guard.reset();
            }
            if (initial.frozen) {
                auto before = sqlite3_total_changes(catalog.get());
                if (code = execute(catalog.get(),
                                   "DELETE FROM memory_settings WHERE key='frozen_generation'");
                    code != SQLITE_OK)
                    return finish(Stage::clear, 0, code);
                if (sqlite3_changes(catalog.get()) != 1 ||
                    sqlite3_total_changes(catalog.get()) != before + 1)
                    return finish(Stage::clear, 0, SQLITE_CORRUPT);
                auto cleared = select(catalog.get());
                if (auto* failed = std::get_if<int>(&cleared))
                    return finish(Stage::clear, 0, *failed);
                if (std::get<Selection>(cleared).frozen)
                    return finish(Stage::clear, 0, SQLITE_CORRUPT);
            }
            if (code = execute(catalog.get(), "COMMIT"); code != SQLITE_OK)
                return finish(Stage::catalogue_commit, 0, code, false, initial.frozen);
            if (initial.frozen)
                result.catalogue = Extent::committed;
            return finish(Stage::complete);
        }
    };
    return Transaction{}.recover_fence(transfer::move(root));
}
}
