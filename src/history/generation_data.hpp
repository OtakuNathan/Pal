#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "generation_import.hpp"
#include "catalogue_metadata.hpp"
#include "pal_native/utf8_validate.hpp"
#include <openssl/evp.h>
#include <array>
#include <charconv>
#include <cmath>
#include <tuple>

namespace pal::native_v1::memory::data {
enum class Operation : unsigned {
    cursor,
    digest,
    snapshot,
    replay,
    reserve_snapshot,
    workspace_snapshot
};
enum class Stage {
    complete,
    input,
    catalogue,
    generation,
    lease,
    open,
    begin,
    schema,
    read,
    backup,
    guard,
    replay,
    digest,
    commit,
    cleanup
};
enum class Extent { not_applied, committed, unknown };
struct Cursor {
    std::uint64_t value;
};
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, crypto = 0, cleanup = 0;
    Extent candidate = Extent::not_applied, catalogue = Extent::not_applied;
    bool created = false;
    std::uint64_t cursor = 0;
    std::string digest, table;
    std::vector<std::string> documents;
};
namespace detail {
using persistence::Descriptor;
using catalogue::detail::exec;
using catalogue::detail::identifier;
using generation::detail::Table;
using generation::detail::quoted;
// The order is part of the pre-existing portable digest format.
inline constexpr std::array<Table, 6> tables{
    generation::detail::content[0],   generation::detail::content[1],
    generation::detail::content[2],   generation::detail::auxiliary[0],
    generation::detail::auxiliary[2], generation::detail::auxiliary[1]};
using metadata::detail::statement;
using metadata::detail::done;
struct Files {
    Descriptor root, memory, generations, directory, reader, writer;
    std::string path;
    int open(std::string base, std::string id, bool create) {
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
        if (create && ::mkdirat(generations.get(), id.c_str(), 0700) && errno != EEXIST)
            return errno;
        directory.reset(Descriptor(::pal::native_v1::posix::open_at(
            generations.get(), id.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!directory.valid())
            return errno;
        path.assign(base + "/memory/generations/" + id + "/memory.sqlite3");
        if (!create && !fence::detail::regular(directory.get(), "memory.sqlite3"))
            return errno;
        return 0;
    }
    int lock(Descriptor* value, char const* name, bool exclusive, bool create) {
        value->reset(Descriptor(::pal::native_v1::posix::open_at(
            directory.get(), name,
            (create ? O_RDWR | O_CREAT : O_RDONLY) | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600)));
        if (!value->valid())
            return errno;
        struct stat held{}, named{};
        if (::fstat(value->get(), &held) || !S_ISREG(held.st_mode))
            return EINVAL;
        int code;
        do {
            code = ::flock(value->get(), (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB);
        } while (code && errno == EINTR);
        if (code)
            return errno;
        if (::fstatat(directory.get(), name, &named, AT_SYMLINK_NOFOLLOW) ||
            held.st_dev != named.st_dev || held.st_ino != named.st_ino)
            return ESTALE;
        return 0;
    }
    int open_workspace(std::string destination) {
        auto slash = destination.rfind('/');
        if (slash == destination.npos || slash == 0 || !destination.starts_with('/') ||
            destination.substr(slash + 1) != "source.sqlite3" ||
            destination.find('\0') != destination.npos)
            return EINVAL;
        auto parent = destination.substr(0, slash);
        directory.reset(Descriptor(::pal::native_v1::posix::open_file(
            parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!directory.valid())
            return errno;
        path.assign(transfer::move(destination));
        return lock(&writer, "source.snapshot.lock", true, true);
    }
    int source_lock() {
        return lock(&reader, "readers.lock", false, false);
    }
    int target_lock(bool create) {
        if (auto code = lock(&writer, "writer.lock", true, true))
            return code;
        return lock(&reader, "readers.lock", create, create);
    }
    int close() noexcept {
        int error = 0;
        for (auto* fd : {&reader, &writer, &directory, &generations, &memory, &root})
            if (auto code = fd->close(); code && !error)
                error = code;
        return error;
    }
};
inline int registered(sqlite3* db, std::string id, bool private_only) {
    auto prepared = statement(
        db,
        private_only
            ? "SELECT 1 FROM generations WHERE generation_id=?1 AND collected=0 AND retired_at IS NULL AND published_at IS NULL"
            : "SELECT 1 FROM generations WHERE generation_id=?1 AND collected=0",
        transfer::move(id));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code != SQLITE_ROW)
        return code == SQLITE_DONE ? SQLITE_NOTFOUND : code;
    return done(stmt.get());
}
inline int reserve(sqlite3* db, std::string id, std::string stamp) {
    auto prepared =
        statement(db, "INSERT INTO generations VALUES(?1,?2,NULL,NULL,0)", transfer::move(id));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    if (auto code = sqlite::bind_text(stmt.get(), 2, stamp); code != SQLITE_OK)
        return code;
    auto before = sqlite3_total_changes(db);
    if (auto code = done(stmt.get()); code != SQLITE_OK)
        return code;
    return sqlite3_total_changes(db) == before + 1 ? SQLITE_OK : SQLITE_CORRUPT;
}
inline std::variant<sqlite::Database, int> open(std::string path, bool read_only) {
    auto result = generation::detail::open(transfer::move(path), read_only);
    if (auto* error = std::get_if<int>(&result))
        return *error;
    auto db = std::get<sqlite::Database>(transfer::move(result));
    auto code = sqlite3_busy_timeout(db.get(), 250);
    if (code != SQLITE_OK)
        return code;
    if (code = exec(db.get(), read_only ? "PRAGMA query_only=ON" : "PRAGMA foreign_keys=ON");
        code != SQLITE_OK)
        return code;
    return db;
}
inline std::variant<std::uint64_t, int> cursor(sqlite3* db) {
    auto prepared = statement(db, "SELECT COALESCE(MAX(seq),0) FROM memory_change_log");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code != SQLITE_ROW)
        return code;
    auto value = sqlite3_column_int64(stmt.get(), 0);
    if (sqlite3_column_type(stmt.get(), 0) != SQLITE_INTEGER || value < 0)
        return SQLITE_CORRUPT;
    if (code = done(stmt.get()); code != SQLITE_OK)
        return code;
    return static_cast<std::uint64_t>(value);
}
inline int schema_code(sqlite3* db, Table table) {
    auto columns = generation::detail::columns(db, table);
    if (auto* error = std::get_if<int>(&columns))
        return *error;
    auto* values = &std::get<std::set<std::string>>(columns);
    if (values->size() != table.columns.size())
        return SQLITE_CORRUPT;
    for (auto column : table.columns)
        if (!values->contains(column.name))
            return SQLITE_CORRUPT;
    return SQLITE_OK;
}
inline bool json_string(std::string* out, std::string_view value) {
    if (!utf8::valid_utf8(value))
        return false;
    constexpr char hex[] = "0123456789abcdef";
    *out += '"';
    for (char byte : value) {
        auto ch = static_cast<unsigned char>(byte);
        switch (ch) {
        case '"':
            *out += "\\\"";
            break;
        case '\\':
            *out += "\\\\";
            break;
        case '\b':
            *out += "\\b";
            break;
        case '\t':
            *out += "\\t";
            break;
        case '\n':
            *out += "\\n";
            break;
        case '\f':
            *out += "\\f";
            break;
        case '\r':
            *out += "\\r";
            break;
        default:
            if (ch < 32) {
                *out += "\\u00";
                *out += hex[ch >> 4];
                *out += hex[ch & 15];
            } else
                *out += static_cast<char>(ch);
        }
    }
    *out += '"';
    return true;
}
inline bool json_float(std::string* out, double value) {
    if (std::isnan(value)) {
        *out += "NaN";
        return true;
    }
    if (std::isinf(value)) {
        *out += std::signbit(value) ? "-Infinity" : "Infinity";
        return true;
    }
    // Python's existing compact JSON uses shortest round-trip digits,
    // fixed notation for decimal exponents [-4,15], and two-digit
    // signed exponents elsewhere. Preserve that durable digest format.
    char buffer[128];
    auto result =
        std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::scientific);
    if (result.ec != std::errc{})
        return false;
    std::string_view raw(buffer, result.ptr);
    if (raw.starts_with('-')) {
        *out += '-';
        raw.remove_prefix(1);
    }
    auto e = raw.find('e');
    if (e == raw.npos)
        return false;
    auto power = raw.substr(e + 1);
    if (power.starts_with('+'))
        power.remove_prefix(1);
    int exponent = 0;
    auto parsed = std::from_chars(power.data(), power.data() + power.size(), exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != power.data() + power.size())
        return false;
    std::string digits;
    for (char c : raw.substr(0, e))
        if (c != '.')
            digits += c;
    if (digits.empty())
        return false;
    if (exponent < -4 || exponent >= 16) {
        *out += digits[0];
        if (digits.size() > 1) {
            *out += '.';
            *out += digits.substr(1);
        }
        *out += 'e';
        *out += exponent < 0 ? '-' : '+';
        auto abs = exponent < 0 ? -exponent : exponent;
        if (abs < 10)
            *out += '0';
        *out += std::to_string(abs);
    } else {
        auto point = exponent + 1;
        if (point <= 0) {
            *out += "0.";
            out->append(static_cast<std::size_t>(-point), '0');
            *out += digits;
        } else if (static_cast<std::size_t>(point) >= digits.size()) {
            *out += digits;
            out->append(static_cast<std::size_t>(point) - digits.size(), '0');
            *out += ".0";
        } else {
            auto split = static_cast<std::size_t>(point);
            out->append(digits, 0, split);
            *out += '.';
            out->append(digits, split);
        }
    }
    return true;
}
inline bool json_row(sqlite3_stmt* stmt, std::string* out) {
    out->clear();
    *out += '[';
    for (int i = 0; i < sqlite3_column_count(stmt); ++i) {
        if (i)
            *out += ',';
        switch (sqlite3_column_type(stmt, i)) {
        case SQLITE_NULL:
            *out += "null";
            break;
        case SQLITE_INTEGER:
            *out += std::to_string(sqlite3_column_int64(stmt, i));
            break;
        case SQLITE_FLOAT:
            if (!json_float(out, sqlite3_column_double(stmt, i)))
                return false;
            break;
        case SQLITE_TEXT: {
            auto value = sqlite::column_text(stmt, i);
            if (!value.valid || !value.value || !json_string(out, *value.value))
                return false;
            break;
        }
        default:
            return false; // legacy JSON serialization also rejects binary content
        }
    }
    *out += "]\n";
    return true;
}
inline int digest(sqlite3* db, Receipt* receipt) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    auto update = [ctx = hash.get()](std::string_view value) {
        return EVP_DigestUpdate(ctx, value.data(), value.size()) == 1;
    };
    if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1) {
        receipt->crypto = 1;
        return SQLITE_OK;
    }
    std::string row;
    for (auto table : tables) {
        receipt->table.assign(table.name);
        if (auto code = schema_code(db, table); code != SQLITE_OK)
            return code;
        auto sql = "SELECT * FROM " + quoted(table.name) + " ORDER BY " +
                   quoted(table.columns.front().name);
        auto prepared = statement(db, sql.c_str());
        if (auto* error = std::get_if<int>(&prepared))
            return *error;
        auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
        if (!update(table.name)) {
            receipt->crypto = 1;
            return SQLITE_OK;
        }
        int code;
        for (;;) {
            code = sqlite3_step(stmt.get());
            if (code != SQLITE_ROW)
                break;
            if (!json_row(stmt.get(), &row))
                return SQLITE_MISMATCH;
            if (!update(row)) {
                receipt->crypto = 1;
                return SQLITE_OK;
            }
        }
        if (code != SQLITE_DONE)
            return code;
    }
    unsigned char bytes[EVP_MAX_MD_SIZE];
    unsigned size = 0;
    if (EVP_DigestFinal_ex(hash.get(), bytes, &size) != 1 || size != 32) {
        receipt->crypto = 1;
        return SQLITE_OK;
    }
    constexpr char hex[] = "0123456789abcdef";
    receipt->digest.reserve(64);
    for (unsigned i = 0; i < size; ++i) {
        receipt->digest += hex[bytes[i] >> 4];
        receipt->digest += hex[bytes[i] & 15];
    }
    receipt->table.clear();
    return SQLITE_OK;
}
struct Prepared {
    sqlite::Statement input, remove, insert, verify;
};
inline int prepare_table(sqlite3* source, sqlite3* dest, Table table, Prepared* out) {
    if (auto code = schema_code(source, table); code != SQLITE_OK)
        return code;
    if (auto code = schema_code(dest, table); code != SQLITE_OK)
        return code;
    std::string names, marks;
    for (auto column : table.columns) {
        if (!names.empty()) {
            names += ',';
            marks += ',';
        }
        names += quoted(column.name);
        marks += '?';
    }
    auto where = " WHERE " + quoted(table.columns.front().name) + "=?1", name = quoted(table.name);
    auto select = "SELECT " + names + " FROM " + name + where,
         remove = "DELETE FROM " + name + where,
         insert = "INSERT INTO " + name + " (" + names + ") VALUES (" + marks + ")";
    for (auto [db, sql, target] :
         {std::tuple{source, &select, &out->input}, std::tuple{dest, &remove, &out->remove},
          std::tuple{dest, &insert, &out->insert}, std::tuple{dest, &select, &out->verify}}) {
        auto prepared = statement(db, sql->c_str());
        if (auto* error = std::get_if<int>(&prepared))
            return *error;
        {
            auto owned = std::get<sqlite::Statement>(transfer::move(prepared));
            target->reset(owned.release());
        }
    }
    return SQLITE_OK;
}
inline int reset(sqlite3_stmt* stmt) {
    auto code = sqlite3_reset(stmt);
    return code == SQLITE_OK ? sqlite3_clear_bindings(stmt) : code;
}
inline int replay_row(Prepared* p, std::string key, std::size_t count) {
    auto* a = p->input.get();
    auto* b = p->remove.get();
    auto* c = p->insert.get();
    auto* d = p->verify.get();
    for (auto* stmt : {a, b, d})
        if (auto code = sqlite::bind_text(stmt, 1, key); code != SQLITE_OK)
            return code;
    auto actual = sqlite3_step(a);
    if (actual != SQLITE_ROW && actual != SQLITE_DONE)
        return actual;
    auto code = done(b);
    if (code != SQLITE_OK)
        return code;
    if (actual == SQLITE_ROW) {
        for (std::size_t i = 0; i < count; ++i)
            if (code = sqlite3_bind_value(c, static_cast<int>(i + 1),
                                          sqlite3_column_value(a, static_cast<int>(i)));
                code != SQLITE_OK)
                return code;
        if (code = done(c); code != SQLITE_OK)
            return code;
        auto found = sqlite3_step(d);
        if (found != SQLITE_ROW)
            return found == SQLITE_DONE ? SQLITE_CORRUPT : found;
        for (std::size_t i = 0; i < count; ++i)
            if (!generation::detail::same(a, d, static_cast<int>(i)))
                return SQLITE_CORRUPT;
        if (code = done(a); code != SQLITE_OK)
            return code;
        if (code = done(d); code != SQLITE_OK)
            return code;
    } else if (code = done(d); code != SQLITE_OK)
        return code;
    for (auto* stmt : {a, b, c, d})
        if (code = reset(stmt); code != SQLITE_OK)
            return code;
    return SQLITE_OK;
}
inline int replay(sqlite3* source, sqlite3* dest, std::uint64_t after, std::uint64_t through,
                  Receipt* receipt) {
    if (after > static_cast<std::uint64_t>(std::numeric_limits<sqlite3_int64>::max()))
        return SQLITE_RANGE;
    auto prepared = statement(
        source,
        "SELECT table_name,row_key FROM memory_change_log WHERE seq>?1 AND seq<=?2 ORDER BY seq");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto changes = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_bind_int64(changes.get(), 1, static_cast<sqlite3_int64>(after));
    if (code != SQLITE_OK)
        return code;
    if (code = sqlite3_bind_int64(changes.get(), 2, static_cast<sqlite3_int64>(through));
        code != SQLITE_OK)
        return code;
    std::array<std::optional<Prepared>, tables.size()> statements;
    std::set<std::string> documents;
    for (;;) {
        code = sqlite3_step(changes.get());
        if (code != SQLITE_ROW)
            break;
        auto name = sqlite::column_text(changes.get(), 0),
             key = sqlite::column_text(changes.get(), 1);
        if (!name.valid || !name.value || !key.valid || !key.value || !utf8::valid_utf8(*key.value))
            return SQLITE_CORRUPT;
        std::size_t i = 0;
        for (; i < tables.size() && *name.value != tables[i].name; ++i) {
        }
        if (i == tables.size())
            return SQLITE_CORRUPT;
        receipt->table.assign(tables[i].name);
        auto* slot = &statements[i];
        if (!*slot) {
            slot->emplace();
            if (auto error = prepare_table(source, dest, tables[i], &**slot))
                return error;
        }
        if (auto error = replay_row(&**slot, *key.value, tables[i].columns.size()))
            return error;
        if (i < 2)
            documents.insert((i == 0 ? "fact:" : "case:") + *key.value);
    }
    if (code != SQLITE_DONE)
        return code;
    receipt->documents.assign(documents.begin(), documents.end());
    receipt->table.clear();
    return SQLITE_OK;
}
}
enum class Workspace { file, private_preview };
inline Receipt run(std::string root, unsigned action, std::string source_id,
                   std::string candidate_id, std::uint64_t after, std::string stamp,
                   Workspace layout) {
    using namespace detail;
    struct Transaction {
        Receipt result;
        metadata::detail::Connection catalogue;
        Files source_files, candidate_files;
        sqlite::Database source, candidate;
        bool candidate_commit = false, catalogue_commit = false, candidate_mutation = false,
             catalogue_mutation = false;
        Receipt finish(Stage stage, int system, int code) {
            result.stage = stage;
            result.system = system;
            result.sqlite = code;
            auto close = [this, stage](sqlite::Database* db, Extent* extent, bool committing,
                                       bool mutating) {
                if (!*db)
                    return;
                if (!sqlite3_get_autocommit(db->get())) {
                    if (auto failed = exec(db->get(), "ROLLBACK"); failed != SQLITE_OK) {
                        if (extent && mutating)
                            *extent = Extent::unknown;
                        if (!result.cleanup)
                            result.cleanup = failed;
                    }
                } else if (extent && committing && stage != Stage::complete)
                    *extent = Extent::unknown;
                if (auto error = generation::detail::close(db); error && !result.cleanup)
                    result.cleanup = error;
            };
            close(&candidate, &result.candidate, candidate_commit, candidate_mutation);
            close(&source, nullptr, false, false);
            close(&catalogue.db, &result.catalogue, catalogue_commit, catalogue_mutation);
            for (auto* file : {&candidate_files, &source_files})
                if (auto error = file->close(); error && !result.cleanup)
                    result.cleanup = error;
            for (auto* fd : {&catalogue.directory, &catalogue.root})
                if (auto error = fd->close(); error && !result.cleanup)
                    result.cleanup = error;
            if (result.cleanup && stage == Stage::complete)
                result.stage = Stage::cleanup;
            return std::exchange(result, {});
        }
        Receipt finish(Stage stage, int system) {
            return finish(transfer::move(stage), system, 0);
        }

    } tx;
    if (root.empty() || root.find('\0') != root.npos || !identifier(source_id) ||
        action > static_cast<unsigned>(Operation::workspace_snapshot))
        return tx.finish(Stage::input, EINVAL);
    auto op = static_cast<Operation>(action);
    bool workspace = op == Operation::workspace_snapshot;
    bool preview = layout == Workspace::private_preview;
    if (preview && (!workspace || candidate_id.size() != 32 ||
                    candidate_id.find_first_not_of("0123456789abcdef") != candidate_id.npos))
        return tx.finish(Stage::input, EINVAL);
    bool snapshot = op == Operation::snapshot || op == Operation::reserve_snapshot || workspace;
    bool writing = snapshot || op == Operation::replay;
    bool reserve_new = op == Operation::reserve_snapshot;
    if ((writing && !workspace && (!identifier(candidate_id) || candidate_id == source_id)) ||
        (!writing && !candidate_id.empty()) ||
        (reserve_new && (stamp.empty() || stamp.find('\0') != stamp.npos)))
        return tx.finish(Stage::input, EINVAL);
    if (!tx.catalogue.open(root, reserve_new))
        return tx.finish(Stage::catalogue, tx.catalogue.system, tx.catalogue.code);
    auto catalog = tx.catalogue.db.get();
    auto code = exec(catalog, reserve_new ? "BEGIN IMMEDIATE" : "BEGIN");
    if (code != SQLITE_OK)
        return tx.finish(Stage::catalogue, 0, code);
    if (reserve_new) {
        if (code = sqlite3_busy_timeout(catalog, 0); code != SQLITE_OK)
            return tx.finish(Stage::catalogue, 0, code);
    }
    if (code = registered(catalog, source_id, false); code != SQLITE_OK)
        return tx.finish(Stage::catalogue, 0, code);
    if (reserve_new) {
        tx.catalogue_mutation = true;
        if (code = reserve(catalog, candidate_id, stamp); code != SQLITE_OK)
            return tx.finish(Stage::catalogue, 0, code);
        tx.catalogue_commit = true;
        if (code = exec(catalog, "COMMIT"); code != SQLITE_OK)
            return tx.finish(Stage::commit, 0, code);
        tx.result.catalogue = Extent::committed;
        tx.catalogue_commit = false;
        tx.catalogue_mutation = false;
        if (code = sqlite3_busy_timeout(catalog, 250); code != SQLITE_OK)
            return tx.finish(Stage::catalogue, 0, code);
    } else {
        if (writing && !workspace) {
            if (code = registered(catalog, candidate_id, true); code != SQLITE_OK)
                return tx.finish(Stage::catalogue, 0, code);
        }
        if (code = exec(catalog, "ROLLBACK"); code != SQLITE_OK)
            return tx.finish(Stage::catalogue, 0, code);
    }
    if (auto error = tx.source_files.open(root, source_id, false))
        return tx.finish(Stage::generation, error);
    if (auto error = tx.source_files.source_lock())
        return tx.finish(Stage::lease, error);
    if (preview) {
        if (auto error =
                tx.candidate_files.open(root + "/memory/dry_runs/" + candidate_id, "preview", true))
            return tx.finish(Stage::generation, error);
        if (auto error = tx.candidate_files.target_lock(true))
            return tx.finish(Stage::lease, error);
    } else if (workspace) {
        if (auto error = tx.candidate_files.open_workspace(candidate_id))
            return tx.finish(Stage::generation, error);
    } else if (writing) {
        if (auto error = tx.candidate_files.open(root, candidate_id, snapshot))
            return tx.finish(Stage::generation, error);
        if (auto error = tx.candidate_files.target_lock(snapshot))
            return tx.finish(Stage::lease, error);
    }
    // Reobserve catalogue identity after acquiring the exact filesystem
    // exclusion, not from the snapshot used to reserve the candidate.
    if (code = exec(catalog, "BEGIN"); code != SQLITE_OK)
        return tx.finish(Stage::catalogue, 0, code);
    if (code = registered(catalog, source_id, false); code != SQLITE_OK)
        return tx.finish(Stage::catalogue, 0, code);
    if (writing && !workspace) {
        if (code = registered(catalog, candidate_id, true); code != SQLITE_OK)
            return tx.finish(Stage::catalogue, 0, code);
    }
    auto opened = open(tx.source_files.path, true);
    if (auto* error = std::get_if<int>(&opened))
        return tx.finish(Stage::open, 0, *error);
    {
        auto owned = std::get<sqlite::Database>(transfer::move(opened));
        tx.source.reset(owned.release());
    }
    if (code = exec(tx.source.get(), "BEGIN"); code != SQLITE_OK)
        return tx.finish(Stage::begin, 0, code);
    auto observed = cursor(tx.source.get());
    if (auto* error = std::get_if<int>(&observed))
        return tx.finish(Stage::read, 0, *error);
    tx.result.cursor = std::get<std::uint64_t>(observed);
    if (!writing) {
        if (op == Operation::digest) {
            code = digest(tx.source.get(), &tx.result);
            if (code != SQLITE_OK || tx.result.crypto)
                return tx.finish(Stage::digest, 0, code);
        }
        return tx.finish(Stage::complete, 0, 0);
    }
    if (snapshot) {
        auto name = workspace && !preview ? "source.sqlite3" : "memory.sqlite3";
        Descriptor file(::pal::native_v1::posix::open_at(
            tx.candidate_files.directory.get(), name,
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (file.valid())
            tx.result.created = true;
        else if (workspace && !preview && errno == EEXIST) {
            // Dreaming can recapture the same private run after a source change.
            // SQLite backup replaces its own committed private database, not
            // the registered generation. An alias to the source is refused.
            file.reset(Descriptor(
                ::pal::native_v1::posix::open_at(tx.candidate_files.directory.get(), name,
                                                 O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)));
            if (!file.valid())
                return tx.finish(Stage::generation, errno);
            struct stat target{}, origin{};
            if (::fstat(file.get(), &target) ||
                ::fstatat(tx.source_files.directory.get(), "memory.sqlite3", &origin,
                          AT_SYMLINK_NOFOLLOW))
                return tx.finish(Stage::generation, errno);
            if (!S_ISREG(target.st_mode) ||
                (target.st_dev == origin.st_dev && target.st_ino == origin.st_ino))
                return tx.finish(Stage::generation, EINVAL);
        } else
            return tx.finish(Stage::generation, errno);
        if (auto error = file.close())
            return tx.finish(Stage::generation, error);
    }
    auto target = open(tx.candidate_files.path, false);
    if (auto* error = std::get_if<int>(&target))
        return tx.finish(Stage::open, 0, *error);
    {
        auto owned = std::get<sqlite::Database>(transfer::move(target));
        tx.candidate.reset(owned.release());
    }
    if (snapshot) {
        auto* backup = sqlite3_backup_init(tx.candidate.get(), "main", tx.source.get(), "main");
        if (!backup)
            return tx.finish(Stage::backup, 0, sqlite3_errcode(tx.candidate.get()));
        auto copied = sqlite3_backup_step(backup, -1);
        auto final = sqlite3_backup_finish(backup);
        if (copied != SQLITE_DONE || final != SQLITE_OK) {
            if (copied == SQLITE_DONE)
                tx.result.candidate = Extent::unknown;
            return tx.finish(Stage::backup, 0, final != SQLITE_OK ? final : copied);
        }
        tx.result.candidate = Extent::committed;
        auto target_cursor = cursor(tx.candidate.get());
        if (auto* error = std::get_if<int>(&target_cursor))
            return tx.finish(Stage::read, 0, *error);
        if (std::get<std::uint64_t>(target_cursor) != tx.result.cursor)
            return tx.finish(Stage::backup, 0, SQLITE_CORRUPT);
    }
    if (code = exec(tx.candidate.get(), "BEGIN IMMEDIATE"); code != SQLITE_OK)
        return tx.finish(Stage::begin, 0, code);
    if (code = sqlite3_busy_timeout(tx.candidate.get(), 0); code != SQLITE_OK)
        return tx.finish(Stage::begin, 0, code);
    auto guard = fence::detail::guard_state(tx.candidate.get());
    if (auto* error = std::get_if<int>(&guard))
        return tx.finish(Stage::guard, 0, *error);
    auto writable = std::get<std::optional<bool>>(guard);
    if (!writable || (!snapshot && !*writable))
        return tx.finish(Stage::guard, 0, SQLITE_CONSTRAINT);
    if (snapshot) {
        if (!*writable) {
            tx.candidate_mutation = true;
            auto before = sqlite3_total_changes(tx.candidate.get());
            if (code = exec(
                    tx.candidate.get(),
                    "UPDATE memory_generation_guard SET writable=1 WHERE singleton=1 AND writable=0");
                code != SQLITE_OK)
                return tx.finish(Stage::guard, 0, code);
            if (sqlite3_total_changes(tx.candidate.get()) != before + 1)
                return tx.finish(Stage::guard, 0, SQLITE_CORRUPT);
            auto observed = fence::detail::guard_state(tx.candidate.get());
            if (auto* error = std::get_if<int>(&observed))
                return tx.finish(Stage::guard, 0, *error);
            if (std::get<std::optional<bool>>(observed) != true)
                return tx.finish(Stage::guard, 0, SQLITE_CORRUPT);
        }
    } else {
        tx.candidate_mutation = true;
        if (code = replay(tx.source.get(), tx.candidate.get(), after, tx.result.cursor, &tx.result);
            code != SQLITE_OK)
            return tx.finish(Stage::replay, 0, code);
    }
    tx.candidate_commit = true;
    if (code = exec(tx.candidate.get(), "COMMIT"); code != SQLITE_OK)
        return tx.finish(Stage::commit, 0, code);
    tx.result.candidate = Extent::committed;
    tx.candidate_commit = false;
    return tx.finish(Stage::complete, 0, 0);
}
inline Receipt run(std::string root, unsigned action, std::string source_id,
                   std::string candidate_id, std::uint64_t after, std::string stamp) {
    return run(transfer::move(root), action, transfer::move(source_id),
               transfer::move(candidate_id), after, transfer::move(stamp), Workspace::file);
}

}
