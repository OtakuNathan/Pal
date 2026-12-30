#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "catalogue_init.hpp"
#include "memory_fence.hpp"
#include <cstring>
#include <set>
#include <span>

namespace pal::native_v1::memory::generation {
enum class Stage {
    complete,
    input,
    source,
    candidate,
    lock,
    begin,
    schema,
    copy,
    verify,
    import_commit,
    seal,
    checkpoint,
    durability,
    catalogue,
    publish,
    publish_commit,
    cleanup
};
enum class Extent { not_applied, committed, unknown };
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent candidate = Extent::not_applied, catalogue = Extent::not_applied;
    std::string generation, table;
};
struct Import {
    std::string root, legacy, timestamp;
};
struct Publish {
    std::string root, generation, timestamp, legacy;
};
namespace detail {
using persistence::Descriptor;
enum class Default {
    required,
    null,
    empty,
    zero,
    one,
    stamp,
    system,
    task,
    object,
    active,
    primary,
    provider,
    processing,
    pending
};
struct Column {
    char const* name;
    Default fallback = Default::required;
};
using D = Default;
inline constexpr Column facts[] = {{"fact_id"},
                                   {"scope", D::system},
                                   {"task_id", D::null},
                                   {"title", D::null},
                                   {"summary", D::empty},
                                   {"search_text", D::empty},
                                   {"canonical_key", D::null},
                                   {"dedupe_fingerprint", D::null},
                                   {"payload_blob", D::object},
                                   {"lifecycle", D::active},
                                   {"content_revision", D::one},
                                   {"use_count", D::zero},
                                   {"last_used_at", D::null},
                                   {"created_at", D::stamp},
                                   {"updated_at", D::stamp}};
inline constexpr Column cases[] = {{"case_id"},
                                   {"scope", D::task},
                                   {"task_id", D::null},
                                   {"title", D::null},
                                   {"summary", D::empty},
                                   {"situation_text", D::empty},
                                   {"task_text", D::empty},
                                   {"action_text", D::empty},
                                   {"result_text", D::empty},
                                   {"search_text", D::empty},
                                   {"canonical_key", D::null},
                                   {"dedupe_fingerprint", D::null},
                                   {"payload_blob", D::object},
                                   {"lifecycle", D::active},
                                   {"content_revision", D::one},
                                   {"use_count", D::zero},
                                   {"last_used_at", D::null},
                                   {"created_at", D::stamp},
                                   {"updated_at", D::stamp}};
inline constexpr Column topics[] = {
    {"topic_id"}, {"document_id"}, {"topic"}, {"normalized_topic"}, {"created_at", D::stamp}};
inline constexpr Column embeddings[] = {{"embedding_id"},
                                        {"document_id"},
                                        {"embedding_kind", D::primary},
                                        {"provider_id", D::provider},
                                        {"model_name"},
                                        {"model_revision", D::null},
                                        {"text_processing_version", D::processing},
                                        {"source_text_hash"},
                                        {"embedding_norm", D::null},
                                        {"index_status", D::pending},
                                        {"last_error", D::null},
                                        {"created_at", D::stamp},
                                        {"updated_at", D::stamp}};
inline constexpr Column vectors[] = {
    {"embedding_id"}, {"vector_blob"}, {"dimension"}, {"updated_at", D::stamp}};
inline constexpr Column mutations[] = {{"mutation_id"}, {"request_hash"}, {"document_id"}};
inline constexpr Column revisions[] = {{"document_id"},     {"revision"}, {"document_json"},
                                       {"successors_json"}, {"reason"},   {"archived"}};
inline constexpr Column receipts[] = {{"batch_id"}, {"request_hash"}, {"results_json"}};
inline constexpr Column space[] = {{"singleton"}, {"profile_json"}, {"dimension"}};
inline constexpr Column configuration[] = {{"singleton"}, {"configuration_json"}};
struct Table {
    char const* name;
    std::span<Column const> columns;
    bool exact = false;
};
inline constexpr Table content[] = {
    {"memory_facts", facts}, {"memory_cases", cases}, {"memory_topics", topics}};
inline constexpr Table vector_tables[] = {{"memory_embeddings", embeddings},
                                          {"memory_embedding_vec", vectors}};
inline constexpr Table auxiliary[] = {{"memory_mutations", mutations, true},
                                      {"memory_revisions", revisions, true},
                                      {"memory_batch_receipts", receipts, true}};
inline constexpr Table space_table{"memory_embedding_space", space, true},
    configuration_table{"memory_embedding_configuration", configuration, true};
inline std::string quoted(std::string_view name) {
    return "\"" + std::string(name) + "\"";
} // only fixed contract names
inline char const* literal(Default value) noexcept {
    switch (value) {
    case D::null:
        return "NULL";
    case D::empty:
        return "''";
    case D::zero:
        return "0";
    case D::one:
        return "1";
    case D::stamp:
        return "?";
    case D::system:
        return "'system'";
    case D::task:
        return "'task'";
    case D::object:
        return "'{}'";
    case D::active:
        return "'active'";
    case D::primary:
        return "'primary'";
    case D::provider:
        return "'ollama_local_embedding'";
    case D::processing:
        return "'search_text_v1'";
    case D::pending:
        return "'pending'";
    default:
        return nullptr;
    }
}
inline int exec(sqlite3* db, char const* sql) noexcept {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
}
inline std::variant<sqlite::Database, int> open(std::string path, bool read_only) {
    sqlite3* raw = nullptr;
    int flags = (read_only ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE) | SQLITE_OPEN_NOMUTEX;
#ifdef SQLITE_OPEN_NOFOLLOW
    flags |= SQLITE_OPEN_NOFOLLOW;
#endif
    auto code = sqlite3_open_v2(path.c_str(), &raw, flags, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_busy_timeout(raw, 0); code != SQLITE_OK)
        return code;
    return db;
}
inline std::variant<bool, int> present(sqlite3* db, std::string_view table) {
    sqlite3_stmt* raw = nullptr;
    auto code =
        sqlite3_prepare_v2(db, "SELECT type FROM sqlite_master WHERE name=?", -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite::bind_text(raw, 1, table); code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code == SQLITE_DONE)
        return false;
    if (code != SQLITE_ROW)
        return code;
    auto type = sqlite::column_text(raw, 0);
    if (!type.valid || type.value != "table")
        return SQLITE_CORRUPT;
    if (code = sqlite3_step(raw); code != SQLITE_DONE)
        return code == SQLITE_ROW ? SQLITE_CORRUPT : code;
    return true;
}
inline std::variant<std::set<std::string>, int> columns(sqlite3* db, Table table) {
    auto sql = "PRAGMA table_info(" + quoted(table.name) + ")";
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    std::set<std::string> result;
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        auto name = sqlite::column_text(raw, 1);
        if (!name.valid || !name.value || !result.insert(std::exchange(*name.value, {})).second)
            return SQLITE_CORRUPT;
    }
    if (code != SQLITE_DONE)
        return code;
    return result;
}
inline bool same(sqlite3_stmt* a, sqlite3_stmt* b, int i) noexcept {
    auto kind = sqlite3_column_type(a, i);
    if (kind != sqlite3_column_type(b, i))
        return false;
    if (kind == SQLITE_NULL)
        return true;
    if (kind == SQLITE_INTEGER)
        return sqlite3_column_int64(a, i) == sqlite3_column_int64(b, i);
    if (kind == SQLITE_FLOAT)
        return sqlite3_column_double(a, i) == sqlite3_column_double(b, i);
    auto* x = static_cast<unsigned char const*>(sqlite3_column_blob(a, i));
    auto* y = static_cast<unsigned char const*>(sqlite3_column_blob(b, i));
    auto n = sqlite3_column_bytes(a, i), m = sqlite3_column_bytes(b, i);
    if (n != m)
        return false;
    return n == 0 || (x && y && std::memcmp(x, y, static_cast<std::size_t>(n)) == 0);
}
inline int copy_table(sqlite3* source, sqlite3* dest, Table table, std::string_view stamp) {
    auto exists = present(source, table.name);
    if (auto* error = std::get_if<int>(&exists))
        return *error;
    if (!std::get<bool>(exists))
        return SQLITE_OK;
    auto source_columns = columns(source, table), target_columns = columns(dest, table);
    if (auto* error = std::get_if<int>(&source_columns))
        return *error;
    if (auto* error = std::get_if<int>(&target_columns))
        return *error;
    auto const* old = &std::get<std::set<std::string>>(source_columns);
    auto const* target = &std::get<std::set<std::string>>(target_columns);
    if (target->size() != table.columns.size() ||
        (table.exact && old->size() != table.columns.size()))
        return SQLITE_CORRUPT;
    std::string names, expressions, parameters;
    for (auto column : table.columns) {
        if (!target->contains(column.name))
            return SQLITE_CORRUPT;
        if (!names.empty()) {
            names += ',';
            expressions += ',';
            parameters += ',';
        }
        names += quoted(column.name);
        parameters += '?';
        if (old->contains(column.name))
            expressions += quoted(column.name);
        else if (table.exact || column.fallback == D::required)
            return SQLITE_CORRUPT;
        else
            expressions += literal(column.fallback);
    }
    auto order = " ORDER BY " + quoted(table.columns.front().name);
    auto select_source = "SELECT " + expressions + " FROM " + quoted(table.name) + order;
    auto select_target = "SELECT " + names + " FROM " + quoted(table.name) + order;
    auto insert =
        "INSERT INTO " + quoted(table.name) + " (" + names + ") VALUES (" + parameters + ")";
    auto deletion = "DELETE FROM " + quoted(table.name);
    sqlite3_stmt *a = nullptr, *b = nullptr, *c = nullptr;
    auto code = sqlite3_prepare_v2(source, select_source.c_str(), -1, &a, nullptr);
    sqlite::Statement input(a);
    if (code != SQLITE_OK)
        return code;
    for (int i = 1; i <= sqlite3_bind_parameter_count(a); ++i)
        if (code = sqlite::bind_text(a, i, stamp); code != SQLITE_OK)
            return code;
    if (code = exec(dest, deletion.c_str()); code != SQLITE_OK)
        return code;
    code = sqlite3_prepare_v2(dest, insert.c_str(), -1, &b, nullptr);
    sqlite::Statement output(b);
    if (code != SQLITE_OK)
        return code;
    for (;;) {
        code = sqlite3_step(a);
        if (code != SQLITE_ROW)
            break;
        for (std::size_t i = 0; i < table.columns.size(); ++i)
            if (code = sqlite3_bind_value(b, static_cast<int>(i + 1),
                                          sqlite3_column_value(a, static_cast<int>(i)));
                code != SQLITE_OK)
                return code;
        if (code = sqlite3_step(b); code != SQLITE_DONE)
            return code;
        if (code = sqlite3_reset(b); code != SQLITE_OK)
            return code;
        if (code = sqlite3_clear_bindings(b); code != SQLITE_OK)
            return code;
    }
    if (code != SQLITE_DONE)
        return code;
    output.reset();
    if (code = sqlite3_reset(a); code != SQLITE_OK)
        return code;
    code = sqlite3_prepare_v2(dest, select_target.c_str(), -1, &c, nullptr);
    sqlite::Statement verify(c);
    if (code != SQLITE_OK)
        return code;
    for (;;) {
        code = sqlite3_step(a);
        if (code != SQLITE_ROW)
            break;
        auto actual = sqlite3_step(c);
        if (actual != SQLITE_ROW)
            return actual == SQLITE_DONE ? SQLITE_CORRUPT : actual;
        for (std::size_t i = 0; i < table.columns.size(); ++i)
            if (!same(a, c, static_cast<int>(i)))
                return SQLITE_CORRUPT;
    }
    if (code != SQLITE_DONE)
        return code;
    code = sqlite3_step(c);
    return code == SQLITE_DONE ? SQLITE_OK : code == SQLITE_ROW ? SQLITE_CORRUPT : code;
}
inline std::variant<bool, int> has_space(sqlite3* db) {
    auto exists = present(db, "memory_embedding_space");
    if (auto* error = std::get_if<int>(&exists))
        return *error;
    if (!std::get<bool>(exists))
        return false;
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        db,
        "SELECT singleton,json_valid(profile_json),CASE WHEN json_valid(profile_json) THEN json_type(profile_json) END,dimension FROM memory_embedding_space",
        -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code == SQLITE_DONE)
        return false;
    if (code != SQLITE_ROW)
        return code;
    auto kind = sqlite::column_text(raw, 2);
    if (sqlite3_column_int64(raw, 0) != 1 || sqlite3_column_int(raw, 1) != 1 || !kind.valid ||
        kind.value != "object" ||
        (sqlite3_column_type(raw, 3) != SQLITE_NULL &&
         (sqlite3_column_type(raw, 3) != SQLITE_INTEGER || sqlite3_column_int64(raw, 3) <= 0)))
        return SQLITE_CORRUPT;
    if (code = sqlite3_step(raw); code != SQLITE_DONE)
        return code == SQLITE_ROW ? SQLITE_CORRUPT : code;
    return true;
}
inline int verify_space(sqlite3* db) {
    auto known = has_space(db);
    if (auto* error = std::get_if<int>(&known))
        return *error;
    constexpr char absent[] =
        "SELECT 1 FROM memory_embeddings UNION ALL SELECT 1 FROM memory_embedding_vec LIMIT 1";
    constexpr char mismatch[] =
        "SELECT 1 FROM memory_embeddings e,memory_embedding_space s WHERE s.singleton=1 AND NOT ("
        "json_type(s.profile_json,'$.provider_id') IS NOT NULL AND json_type(s.profile_json,'$.model_name') IS NOT NULL AND "
        "json_type(s.profile_json,'$.model_revision') IS NOT NULL AND json_type(s.profile_json,'$.text_processing_version') IS NOT NULL AND "
        "e.provider_id IS json_extract(s.profile_json,'$.provider_id') AND e.model_name IS json_extract(s.profile_json,'$.model_name') AND "
        "e.model_revision IS json_extract(s.profile_json,'$.model_revision') AND "
        "e.text_processing_version IS json_extract(s.profile_json,'$.text_processing_version')) "
        "UNION ALL SELECT 1 FROM memory_embedding_vec v,memory_embedding_space s WHERE s.singleton=1 AND v.dimension IS NOT s.dimension LIMIT 1";
    sqlite3_stmt* raw = nullptr;
    auto code =
        sqlite3_prepare_v2(db, std::get<bool>(known) ? mismatch : absent, -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    code = sqlite3_step(raw);
    return code == SQLITE_DONE ? SQLITE_OK : code == SQLITE_ROW ? SQLITE_CORRUPT : code;
}
struct Candidate {
    Descriptor root, memory, generations, directory, writer, readers;
    std::string path;
    int open(std::string base, std::string id) {
        root.reset(Descriptor(::pal::native_v1::posix::open_file(
            base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!root.valid())
            return errno;
        memory.reset(Descriptor(::pal::native_v1::posix::open_at(
            root.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!memory.valid())
            return errno;
        generations.reset(Descriptor(::pal::native_v1::posix::open_at(
            memory.get(), "generations", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!generations.valid())
            return errno;
        directory.reset(Descriptor(::pal::native_v1::posix::open_at(
            generations.get(), id.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!directory.valid())
            return errno;
        if (!::pal::native_v1::memory::fence::detail::regular(directory.get(), "memory.sqlite3"))
            return errno;
        path.assign(base + "/memory/generations/" + id + "/memory.sqlite3");
        return 0;
    }
    int lock() {
        for (auto item : {std::pair{&writer, "writer.lock"}, std::pair{&readers, "readers.lock"}}) {
            item.first->reset(Descriptor(::pal::native_v1::posix::open_at(
                directory.get(), item.second,
                O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600)));
            if (!item.first->valid())
                return errno;
            struct stat st{}, named{};
            if (::fstat(item.first->get(), &st) || !S_ISREG(st.st_mode))
                return EINVAL;
            int code;
            do {
                code = ::flock(item.first->get(), LOCK_EX | LOCK_NB);
            } while (code && errno == EINTR);
            if (code)
                return errno;
            if (::fstatat(directory.get(), item.second, &named, AT_SYMLINK_NOFOLLOW) ||
                st.st_dev != named.st_dev || st.st_ino != named.st_ino)
                return ESTALE;
        }
        return 0;
    }
    int close() noexcept {
        int error = 0;
        for (auto* fd : {&readers, &writer, &directory, &generations, &memory, &root})
            if (auto code = fd->close(); code && !error)
                error = code;
        return error;
    }
};
inline void rollback(sqlite3* db, Extent* extent, Receipt* result, bool commit) noexcept {
    if (!db)
        return;
    if (sqlite3_get_autocommit(db)) {
        if (commit)
            *extent = Extent::unknown;
        return;
    }
    auto code = exec(db, "ROLLBACK");
    if (code != SQLITE_OK) {
        *extent = Extent::unknown;
        if (!result->cleanup)
            result->cleanup = code;
    }
}
inline int close(sqlite::Database* db) noexcept {
    if (!*db)
        return 0;
    auto* raw = db->release();
    auto code = sqlite3_close(raw);
    if (code != SQLITE_OK)
        sqlite3_close_v2(raw);
    return code;
}
inline int binding(sqlite3* db, char const* sql, std::string_view id, std::string_view stamp) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite::bind_text(raw, 1, id); code != SQLITE_OK)
        return code;
    if (sqlite3_bind_parameter_count(raw) > 1) {
        if (code = sqlite::bind_text(raw, 2, stamp); code != SQLITE_OK)
            return code;
    }
    code = sqlite3_step(raw);
    return code == SQLITE_DONE ? SQLITE_OK : code;
}
inline int integrity(sqlite3* db) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_step(raw); code != SQLITE_ROW)
        return code;
    auto value = sqlite::column_text(raw, 0);
    if (!value.valid || value.value != "ok")
        return SQLITE_CORRUPT;
    code = sqlite3_step(raw);
    return code == SQLITE_DONE ? SQLITE_OK : SQLITE_CORRUPT;
}
inline Receipt seal_locked(Candidate* candidate, bool clear_log) {
    struct Transaction {
        Receipt result;
        sqlite::Database db;
        Receipt finish(Stage stage, int system, int code, bool committing) {
            result.stage = stage;
            result.system = system;
            result.sqlite = code;
            if (stage != Stage::complete)
                rollback(db.get(), &result.candidate, &result, committing);
            if (auto error = close(&db); error && !result.cleanup)
                result.cleanup = error;
            if (result.cleanup && result.stage == Stage::complete)
                result.stage = Stage::cleanup;
            return std::exchange(result, {});
        }
        Receipt finish(Stage stage, int system, int code) {
            return finish(transfer::move(stage), system, code, false);
        }

    } tx;
    int code = SQLITE_OK;
    auto target = open(candidate->path, false);
    if (auto* error = std::get_if<int>(&target))
        return tx.finish(Stage::candidate, 0, *error);
    {
        auto owned = std::get<sqlite::Database>(transfer::move(target));
        tx.db.reset(owned.release());
    }
    if (code = exec(tx.db.get(), "BEGIN IMMEDIATE"); code != SQLITE_OK)
        return tx.finish(Stage::seal, 0, code);
    auto guard = memory::fence::detail::guard_state(tx.db.get());
    if (auto* error = std::get_if<int>(&guard))
        return tx.finish(Stage::seal, 0, *error);
    if (std::get<std::optional<bool>>(guard) != true)
        return tx.finish(Stage::seal, 0, SQLITE_CORRUPT);
    if (clear_log) {
        if (code = exec(tx.db.get(), "DELETE FROM memory_change_log"); code != SQLITE_OK)
            return tx.finish(Stage::seal, 0, code);
    }
    if (code = integrity(tx.db.get()); code != SQLITE_OK)
        return tx.finish(Stage::verify, 0, code);
    if (code = verify_space(tx.db.get()); code != SQLITE_OK)
        return tx.finish(Stage::verify, 0, code);
    if (code = exec(tx.db.get(), "COMMIT"); code != SQLITE_OK)
        return tx.finish(Stage::seal, 0, code, true);
    tx.result.candidate = Extent::committed;
    int log = -1, checkpoint = -1;
    code = sqlite3_wal_checkpoint_v2(tx.db.get(), nullptr, SQLITE_CHECKPOINT_TRUNCATE, &log,
                                     &checkpoint);
    if (code != SQLITE_OK || log != checkpoint)
        return tx.finish(Stage::checkpoint, 0, code == SQLITE_OK ? SQLITE_BUSY : code);
    if (code = close(&tx.db); code != SQLITE_OK)
        return tx.finish(Stage::checkpoint, 0, code);
    Descriptor file(::pal::native_v1::posix::open_at(candidate->directory.get(), "memory.sqlite3",
                                                     O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!file.valid() || ::fsync(file.get()) || ::fsync(candidate->directory.get()) ||
        ::fsync(candidate->generations.get()))
        return tx.finish(Stage::durability, errno, 0, false);
    if (auto error = file.close())
        return tx.finish(Stage::durability, error, 0, false);
    return tx.finish(Stage::complete, 0, 0, false);
}
}
inline Receipt import_legacy(Import request) {
    using namespace detail;
    struct Transaction {
        Receipt result;
        Candidate candidate;
        sqlite::Database source, dest, catalog;
        Receipt finish(Stage stage, int system, int code, bool committing) {
            result.stage = stage;
            result.system = system;
            result.sqlite = code;
            if (stage != Stage::complete)
                rollback(dest.get(), &result.candidate, &result, committing);
            rollback(source.get(), &result.catalogue, &result, false);
            rollback(catalog.get(), &result.catalogue, &result, false);
            for (auto* db : {&source, &dest, &catalog})
                if (auto error = close(&*db); error && !result.cleanup)
                    result.cleanup = error;
            if (auto error = candidate.close(); error && !result.cleanup)
                result.cleanup = error;
            if (result.cleanup && result.stage == Stage::complete)
                result.stage = Stage::cleanup;
            return std::exchange(result, {});
        }
        Receipt finish(Stage stage, int system) {
            return finish(transfer::move(stage), system, 0, false);
        }

        Receipt finish(Stage stage, int system, int code) {
            return finish(transfer::move(stage), system, code, false);
        }

    } tx;
    tx.result.generation.assign("migrated");

    if (request.root.empty() || request.root.find('\0') != request.root.npos ||
        request.legacy.empty() || request.legacy.find('\0') != request.legacy.npos ||
        (request.timestamp.empty() || request.timestamp.find('\0') != request.timestamp.npos))
        return tx.finish(Stage::input, EINVAL);
    if (auto code = tx.candidate.open(request.root, tx.result.generation))
        return tx.finish(Stage::candidate, code);
    if (auto code = tx.candidate.lock())
        return tx.finish(Stage::lock, code);
    struct stat old{}, target_stat{};
    if (::stat(request.legacy.c_str(), &old) ||
        ::fstatat(tx.candidate.directory.get(), "memory.sqlite3", &target_stat,
                  AT_SYMLINK_NOFOLLOW))
        return tx.finish(Stage::source, errno);
    if (!S_ISREG(old.st_mode) ||
        (old.st_dev == target_stat.st_dev && old.st_ino == target_stat.st_ino))
        return tx.finish(Stage::source, EINVAL);
    auto cat = open(request.root + "/memory/archive.sqlite3", false);
    if (auto* error = std::get_if<int>(&cat))
        return tx.finish(Stage::catalogue, 0, *error);
    {
        auto owned = std::get<sqlite::Database>(transfer::move(cat));
        tx.catalog.reset(owned.release());
    }
    if (auto code = exec(tx.catalog.get(), "BEGIN IMMEDIATE"); code != SQLITE_OK)
        return tx.finish(Stage::catalogue, 0, code);
    auto head = ::pal::native_v1::memory::catalogue::detail::observed_head(tx.catalog.get());
    if (auto* error = std::get_if<int>(&head))
        return tx.finish(Stage::catalogue, 0, *error);
    if (std::get<std::optional<std::string>>(head))
        return tx.finish(Stage::catalogue, 0, SQLITE_BUSY);
    auto opened = open(request.legacy, true);
    if (auto* error = std::get_if<int>(&opened))
        return tx.finish(Stage::source, 0, *error);
    {
        auto owned = std::get<sqlite::Database>(transfer::move(opened));
        tx.source.reset(owned.release());
    }
    auto target = open(tx.candidate.path, false);
    if (auto* error = std::get_if<int>(&target))
        return tx.finish(Stage::candidate, 0, *error);
    {
        auto owned = std::get<sqlite::Database>(transfer::move(target));
        tx.dest.reset(owned.release());
    }
    auto code = exec(tx.source.get(), "BEGIN");
    if (code != SQLITE_OK)
        return tx.finish(Stage::begin, 0, code);
    if (code = exec(tx.dest.get(), "PRAGMA foreign_keys=ON; BEGIN IMMEDIATE;"); code != SQLITE_OK)
        return tx.finish(Stage::begin, 0, code);
    auto known = has_space(tx.source.get());
    if (auto* error = std::get_if<int>(&known))
        return tx.finish(Stage::schema, 0, *error);
    bool embeddings_known = std::get<bool>(known);
    if (!embeddings_known) {
        if (code = exec(
                tx.dest.get(),
                "DELETE FROM memory_embedding_vec;DELETE FROM memory_embeddings;DELETE FROM memory_embedding_space;");
            code != SQLITE_OK)
            return tx.finish(Stage::copy, 0, code);
    }
    auto copy = [owner = &tx, request = &request](Table table) {
        owner->result.table.assign(table.name);
        return copy_table(owner->source.get(), owner->dest.get(), table, request->timestamp);
    };
    for (auto table : content)
        if (code = copy(table); code != SQLITE_OK)
            return tx.finish(Stage::copy, 0, code);
    if (embeddings_known)
        for (auto table : vector_tables)
            if (code = copy(table); code != SQLITE_OK)
                return tx.finish(Stage::copy, 0, code);
    for (auto table : auxiliary)
        if (code = copy(table); code != SQLITE_OK)
            return tx.finish(Stage::copy, 0, code);
    if (embeddings_known)
        for (auto table : {space_table, configuration_table})
            if (code = copy(table); code != SQLITE_OK)
                return tx.finish(Stage::copy, 0, code);
    tx.result.table.clear();
    if (code = exec(tx.dest.get(), "COMMIT"); code != SQLITE_OK)
        return tx.finish(Stage::import_commit, 0, code, true);
    tx.result.candidate = Extent::committed;
    return tx.finish(Stage::complete, 0, 0, false);
}
inline Receipt publish_initial(Publish request) {
    using namespace detail;
    struct Transaction {
        Receipt result;
        Candidate candidate;
        sqlite::Database catalog;
        Receipt finish(Stage stage, int system, int code, bool committing) {
            result.stage = stage;
            result.system = system;
            result.sqlite = code;
            if (stage != Stage::complete) {
                rollback(catalog.get(), &result.catalogue, &result,
                         stage == Stage::publish_commit && committing);
            }
            if (auto error = close(&catalog); error && !result.cleanup)
                result.cleanup = error;
            if (auto error = candidate.close(); error && !result.cleanup)
                result.cleanup = error;
            if (result.cleanup && result.stage == Stage::complete)
                result.stage = Stage::cleanup;
            return std::exchange(result, {});
        }
        Receipt finish(Stage stage, int system, int code) {
            return finish(transfer::move(stage), system, code, false);
        }

    } tx;
    tx.result.generation.assign(request.generation);

    if (request.root.empty() || request.root.find('\0') != request.root.npos ||
        (request.generation != "initial" && request.generation != "migrated") ||
        (request.timestamp.empty() || request.timestamp.find('\0') != request.timestamp.npos))
        return tx.finish(Stage::input, EINVAL, 0, false);
    if (auto code = tx.candidate.open(request.root, request.generation))
        return tx.finish(Stage::candidate, code, 0, false);
    if (auto code = tx.candidate.lock())
        return tx.finish(Stage::lock, code, 0, false);
    auto cat = open(request.root + "/memory/archive.sqlite3", false);
    if (auto* error = std::get_if<int>(&cat))
        return tx.finish(Stage::catalogue, 0, *error);
    {
        auto owned = std::get<sqlite::Database>(transfer::move(cat));
        tx.catalog.reset(owned.release());
    }
    auto code = exec(tx.catalog.get(), "BEGIN IMMEDIATE");
    if (code != SQLITE_OK)
        return tx.finish(Stage::catalogue, 0, code);
    auto head = memory::catalogue::detail::observed_head(tx.catalog.get());
    if (auto* error = std::get_if<int>(&head))
        return tx.finish(Stage::catalogue, 0, *error);
    if (std::get<std::optional<std::string>>(head))
        return tx.finish(Stage::catalogue, 0, SQLITE_BUSY);
    auto sealed = seal_locked(&tx.candidate, true);
    tx.result.candidate = sealed.candidate;
    tx.result.cleanup = sealed.cleanup;
    if (sealed.stage != Stage::complete)
        return tx.finish(sealed.stage, sealed.system, sealed.sqlite);
    auto before = sqlite3_total_changes(tx.catalog.get());
    for (auto sql :
         {"INSERT INTO generations VALUES(?1,?2,?2,NULL,0)", "INSERT INTO memory_head VALUES(1,?1)",
          "INSERT INTO generation_bindings VALUES(?1,'sqlite_vec_l3','{}')"}) {
        if (code = binding(tx.catalog.get(), sql, request.generation, request.timestamp);
            code != SQLITE_OK)
            return tx.finish(Stage::publish, 0, code);
    }
    if (request.generation == "migrated") {
        if (request.legacy.empty() || request.legacy.find('\0') != request.legacy.npos)
            return tx.finish(Stage::input, EINVAL, 0, false);
        if (code = binding(tx.catalog.get(),
                           "INSERT OR REPLACE INTO memory_settings VALUES('migration_source',?1)",
                           request.legacy, "");
            code != SQLITE_OK)
            return tx.finish(Stage::publish, 0, code);
    }
    if (sqlite3_total_changes(tx.catalog.get()) !=
        before + (request.generation == "migrated" ? 4 : 3))
        return tx.finish(Stage::publish, 0, SQLITE_CORRUPT);
    auto verified = memory::catalogue::detail::observed_head(tx.catalog.get());
    if (auto* error = std::get_if<int>(&verified))
        return tx.finish(Stage::publish, 0, *error);
    if (std::get<std::optional<std::string>>(verified) != request.generation)
        return tx.finish(Stage::publish, 0, SQLITE_CORRUPT);
    if (code = exec(tx.catalog.get(), "COMMIT"); code != SQLITE_OK)
        return tx.finish(Stage::publish_commit, 0, code, true);
    tx.result.catalogue = Extent::committed;
    return tx.finish(Stage::complete, 0, 0, false);
}
}
