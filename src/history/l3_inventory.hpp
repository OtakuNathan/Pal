#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../persistence/io.hpp"
#include "l3_inventory_values.hpp"
#include "l3_provider_id.hpp"
#include "embedding_identity.hpp"
#include "catalogue_metadata.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/json_values.hpp"
#include "pal_native/runtime_config.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <set>
#include <array>

namespace pal::native_v1::memory::l3_inventory {
using Json = ir::Json;

namespace detail {
inline bool generation_name(std::string_view value) {
    return !value.empty() && value.size() <= 255 && std::ranges::all_of(value, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_' || c == '-';
    });
}
inline bool same_entry(int directory, char const* name, int fd) {
    struct stat a{}, b{};
    return ::fstat(fd, &a) == 0 && ::fstatat(directory, name, &b, AT_SYMLINK_NOFOLLOW) == 0 &&
           a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
inline p::Descriptor regular(int directory, char const* name) {
    p::Descriptor file(::pal::native_v1::posix::open_at(
        directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat info{};
    if (!file.valid() || ::fstat(file.get(), &info) || !S_ISREG(info.st_mode))
        return {};
    return file;
}
inline std::optional<std::string> text_column(sqlite3_stmt* stmt, int index) {
    auto column = sqlite::column_text(stmt, index);
    if (!column.valid || !column.value || !ir::valid_utf8(*column.value))
        return {};
    return transfer::move(column).value;
}
inline std::variant<sqlite::Database, Fault> open_read(std::string path, Stage stage, int busy_ms) {
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK)
        return Fault{stage, code};
    if (code = sqlite3_busy_timeout(raw, busy_ms); code != SQLITE_OK)
        return Fault{stage, code};
    if (code = sqlite3_exec(raw, "PRAGMA query_only=ON; BEGIN;", nullptr, nullptr, nullptr);
        code != SQLITE_OK)
        return Fault{stage, code};
    return db;
}
inline std::variant<sqlite::Database, Fault> open_read(std::string path, Stage stage) {
    return open_read(transfer::move(path), transfer::move(stage), 0);
}

inline std::variant<ProviderSnapshot, Fault> committed_binding(sqlite3* db) {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(
        db,
        "SELECT h.generation_id,b.provider_id,g.published_at,g.retired_at,g.collected "
        "FROM memory_head h JOIN generations g ON g.generation_id=h.generation_id "
        "JOIN generation_bindings b ON b.generation_id=h.generation_id WHERE h.singleton=1",
        -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return Fault{Stage::catalogue, sqlite3_extended_errcode(db)};
    if (code = sqlite3_step(raw); code != SQLITE_ROW)
        return Fault{Stage::binding, code == SQLITE_DONE ? 0 : sqlite3_extended_errcode(db)};
    auto id = text_column(raw, 0), provider = text_column(raw, 1), published = text_column(raw, 2);
    if (!id || !generation_name(*id) || !provider || !memory::valid_provider_id(*provider) ||
        !published || published->empty() || sqlite3_column_type(raw, 3) != SQLITE_NULL ||
        sqlite3_column_type(raw, 4) != SQLITE_INTEGER || sqlite3_column_int(raw, 4) != 0)
        return Fault{Stage::binding};
    if (sqlite3_step(raw) != SQLITE_DONE)
        return Fault{Stage::binding};
    return ProviderSnapshot{*transfer::move(id), *transfer::move(provider)};
}
// The inventory/embedding readers below still own SQLiteVec's schema.
inline std::variant<std::string, Fault> committed(sqlite3* db) {
    auto binding = committed_binding(db);
    if (auto* fault = std::get_if<Fault>(&binding))
        return *fault;
    auto selected = std::get<ProviderSnapshot>(transfer::move(binding));
    if (selected.provider != "sqlite_vec_l3")
        return Fault{Stage::binding};
    return transfer::move(selected).generation;
}
inline constexpr char active_condition[] =
    "(document_id IN (SELECT 'fact:' || fact_id FROM memory_facts WHERE lifecycle='active') OR "
    "document_id IN (SELECT 'case:' || case_id FROM memory_cases WHERE lifecycle='active'))";
inline std::variant<Inventory, Fault> inventory(sqlite3* db, bool recent) {
    auto sql =
        std::string(
            "WITH active_embeddings AS (SELECT index_status FROM memory_embeddings WHERE ") +
        active_condition +
        ") SELECT (SELECT count(*) FROM memory_facts WHERE lifecycle='active'),"
        "(SELECT count(*) FROM memory_cases WHERE lifecycle='active'),(SELECT count(*) FROM memory_topics),"
        "(SELECT count(*) FROM memory_embeddings),"
        "coalesce(sum(index_status='ready'),0),coalesce(sum(index_status='pending'),0),"
        "coalesce(sum(index_status='stale'),0),coalesce(sum(index_status='failed'),0) FROM active_embeddings";
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr);
    sqlite::Statement stmt(raw);
    if (code != SQLITE_OK)
        return Fault{Stage::inventory, sqlite3_extended_errcode(db)};
    if (code = sqlite3_step(raw); code != SQLITE_ROW)
        return Fault{Stage::inventory, code};
    std::array<std::uint64_t, 8> counts{};
    for (int i = 0; i < 8; ++i) {
        if (sqlite3_column_type(raw, i) != SQLITE_INTEGER || sqlite3_column_int64(raw, i) < 0)
            return Fault{Stage::inventory};
        counts[static_cast<std::size_t>(i)] =
            static_cast<std::uint64_t>(sqlite3_column_int64(raw, i));
    }
    if (sqlite3_step(raw) != SQLITE_DONE)
        return Fault{Stage::inventory, sqlite3_extended_errcode(db)};
    stmt.reset();
    Inventory out{counts[0], counts[1], counts[2], counts[3], counts[4],
                  counts[5], counts[6], counts[7], {}};
    if (!recent)
        return out;
    auto recent_sql =
        std::string(
            "SELECT embedding_id,document_id,embedding_kind,provider_id,model_name,last_error,updated_at FROM memory_embeddings "
            "WHERE index_status='failed' AND ") +
        active_condition + " ORDER BY updated_at DESC,embedding_id DESC LIMIT 5";
    raw = nullptr;
    code = sqlite3_prepare_v2(db, recent_sql.c_str(), -1, &raw, nullptr);
    stmt.reset(raw);
    if (code != SQLITE_OK)
        return Fault{Stage::inventory, sqlite3_extended_errcode(db)};
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        std::array<std::optional<std::string>, 7> fields;
        for (int i = 0; i < 7; ++i) {
            auto value = sqlite::column_text(raw, i);
            if (!value.valid || (!value.value && i != 5) ||
                (value.value && !ir::valid_utf8(*value.value)))
                return Fault{Stage::inventory};
            if (value.value)
                fields[static_cast<std::size_t>(i)].emplace(*std::exchange(value.value, {}));
        }
        out.recent.push_back({std::exchange(*fields[0], {}), std::exchange(*fields[1], {}),
                              std::exchange(*fields[2], {}), std::exchange(*fields[3], {}),
                              std::exchange(*fields[4], {}), std::exchange(fields[5], {}),
                              std::exchange(*fields[6], {})});
    }
    if (code != SQLITE_DONE)
        return Fault{Stage::inventory, sqlite3_extended_errcode(db)};
    return out;
}
inline std::variant<Inventory, Fault> inventory(sqlite3* db) {
    return inventory(db, true);
}

inline std::optional<std::string> migration_public(std::string data) {
    auto parsed = ir::split_json_object_strict(data);
    auto* values = std::get_if<ir::JsonObjectMembers>(&parsed);
    if (!values)
        return {};
    // Existing public journal projection. Preserve exact raw JSON, including
    // arbitrary-width numbers, without returning private journal fields.
    constexpr std::string_view keys[] = {
        "run_id",          "stage",        "source_generation", "candidate_generation",
        "target_identity", "refreshed",    "inventory",         "error",
        "verification",    "model_digest", "remote_only"};
    std::string output = "{";
    for (auto member = (*values).begin(); member != (*values).end(); ++member) {
        if (std::ranges::find(keys, member->key) == std::end(keys))
            continue;
        if (output.size() != 1)
            output += ',';
        output += Json(member->key).dump() + ':' + member->value;
    }
    output += '}';
    return output;
}
inline std::variant<std::string, Fault> migration(int memory_dir) {
    constexpr char name[] = "embedding-migration.json";
    constexpr std::size_t limit = 16 * 1024 * 1024;
    p::Descriptor file(::pal::native_v1::posix::open_at(
        memory_dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return errno == ENOENT
                   ? std::variant<std::string, Fault>(std::string("{}"))
                   : std::variant<std::string, Fault>(Fault{Stage::migration, 0, errno});
    struct stat info{};
    if (::fstat(file.get(), &info) || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) > limit)
        return Fault{Stage::migration};
    std::string data;
    data.reserve(static_cast<std::size_t>(info.st_size));
    char buffer[4096];
    for (;;) {
        auto n = ::read(file.get(), buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 || static_cast<std::size_t>(n) > limit - data.size())
            return Fault{Stage::migration, 0, errno};
        if (!n)
            break;
        data.append(buffer, static_cast<std::size_t>(n));
    }
    if (!same_entry(memory_dir, name, file.get()))
        return Fault{Stage::migration, 0, ESTALE};
    if (auto error = file.close())
        return Fault{Stage::close, 0, error};
    auto output = migration_public(transfer::move(data));
    if (!output)
        return Fault{Stage::migration};
    return *transfer::move(output);
}
inline std::optional<Fault> close_read(sqlite::Database db) {
    auto code = sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr);
    if (code != SQLITE_OK)
        return Fault{Stage::close, code};
    auto* raw = db.release();
    if (code = sqlite3_close(raw); code != SQLITE_OK) {
        sqlite3_close_v2(raw);
        return Fault{Stage::close, code};
    }
    return {};
}
}
// Offline migration observation shares the inventory's exact public journal
// projection. It does not read the generation or require it to exist.
inline std::variant<std::string, Fault> migration_status(p::Descriptor directory) {
    if (!directory.valid())
        return Fault{Stage::migration, 0, EBADF};
    p::Descriptor memory(::pal::native_v1::posix::open_at(
        directory.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!memory.valid() && errno != ENOENT)
        return Fault{Stage::migration, 0, errno};
    auto result = memory.valid() ? detail::migration(memory.get())
                                 : std::variant<std::string, Fault>(std::string("{}"));
    if (auto* fault = std::get_if<Fault>(&result))
        return *fault;
    if (memory.valid() && !detail::same_entry(directory.get(), "memory", memory.get()))
        return Fault{Stage::migration, 0, ESTALE};
    if (auto error = memory.close())
        return Fault{Stage::close, 0, error};
    if (auto error = directory.close())
        return Fault{Stage::close, 0, error};
    return result;
}
// Provider roster observation does not read generation contents, embedding
// vectors or migration reports. It needs only the committed binding.
inline Outcome providers(std::string root, p::Descriptor directory, int busy_ms) {
    p::Descriptor memory(::pal::native_v1::posix::open_at(
        directory.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!memory.valid())
        return Fault{Stage::catalogue, 0, errno};
    auto catalog_file = detail::regular(memory.get(), "archive.sqlite3");
    if (!catalog_file.valid())
        return Fault{Stage::catalogue};
    auto opened = detail::open_read(root + "/memory/archive.sqlite3", Stage::catalogue, busy_ms);
    if (auto* fault = std::get_if<Fault>(&opened))
        return *fault;
    auto db = std::get<sqlite::Database>(transfer::move(opened));
    auto binding = detail::committed_binding(db.get());
    if (auto* fault = std::get_if<Fault>(&binding))
        return *fault;
    if (!detail::same_entry(directory.get(), "memory", memory.get()) ||
        !detail::same_entry(memory.get(), "archive.sqlite3", catalog_file.get()))
        return Fault{Stage::catalogue, 0, ESTALE};
    std::optional<ProviderSnapshot> detached;
    detached.emplace(std::get<ProviderSnapshot>(transfer::move(binding)));
    if (auto fault = detail::close_read(transfer::move(db)))
        return *fault;
    for (auto* fd : {&catalog_file, &memory, &directory})
        if (auto error = fd->close())
            return Fault{Stage::close, 0, error};
    return *transfer::move(detached);
}
inline Outcome providers(std::string root, p::Descriptor directory) {
    return providers(transfer::move(root), transfer::move(directory), 0);
}

// Predict the provider's empty-space claim without actually claiming it.
// Unattributed vectors, even retired ones, prevent a first claim.
inline std::variant<bool, Fault> accepts_profile(sqlite3* db, sqlite3* data, std::string generation,
                                                 EmbeddingIdentity expected) {
    namespace m = metadata::detail;
    metadata::Profile target{{"provider_id", expected.provider},
                             {"model_name", expected.model},
                             {"model_revision", expected.revision},
                             {"text_processing_version", expected.processing},
                             {"configuration_fingerprint", expected.fingerprint}};
    auto binding = m::read_binding(db, transfer::move(generation));
    if (auto* error = std::get_if<int>(&binding))
        return Fault{Stage::catalogue, *error};
    auto row = std::get<std::optional<m::Binding>>(transfer::move(binding));
    if (!row || row->provider != "sqlite_vec_l3")
        return Fault{Stage::binding};
    auto catalogue = m::parse_profile(db, std::exchange(row->json, {}));
    if (auto* error = std::get_if<int>(&catalogue))
        return Fault{Stage::catalogue, *error};
    auto* published = &std::get<metadata::Profile>(catalogue);
    if (!published->empty() && *published != target)
        return false;
    auto prepared =
        m::statement(data, "SELECT profile_json FROM memory_embedding_space WHERE singleton=1");
    if (auto* error = std::get_if<int>(&prepared))
        return Fault{Stage::inventory, *error};
    auto space = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(space.get());
    if (code == SQLITE_DONE) {
        auto vectors = m::statement(
            data,
            "SELECT 1 FROM memory_embeddings UNION ALL SELECT 1 FROM memory_embedding_vec LIMIT 1");
        if (auto* error = std::get_if<int>(&vectors))
            return Fault{Stage::inventory, *error};
        auto exists = sqlite3_step(std::get<sqlite::Statement>(vectors).get());
        if (exists != SQLITE_ROW && exists != SQLITE_DONE)
            return Fault{Stage::inventory, exists};
        return exists == SQLITE_DONE;
    }
    if (code != SQLITE_ROW)
        return Fault{Stage::inventory, code};
    auto raw = detail::text_column(space.get(), 0);
    if (!raw)
        return Fault{Stage::inventory, SQLITE_CORRUPT};
    if (auto rc = m::done(space.get()); rc != SQLITE_OK)
        return Fault{Stage::inventory, rc};
    auto profile = m::parse_profile(data, *transfer::move(raw));
    if (auto* error = std::get_if<int>(&profile))
        return Fault{Stage::inventory, *error};
    return std::get<metadata::Profile>(profile) == target;
}
// The supplied root descriptor is a scoped capability from the exact
// host or offline runtime lease. The committed catalogue read transaction and
// shared generation-reader lock both stay alive through the snapshot.
struct GenerationInventory {
    std::string generation;
    Inventory counts;
    std::optional<std::string> migration;
    bool compatible{};
};
inline std::variant<GenerationInventory, Fault>
inspect_generation(std::string root, p::Descriptor directory,
                   std::optional<EmbeddingIdentity> target) {
    bool maintenance = !target;
    p::Descriptor memory(::pal::native_v1::posix::open_at(
        directory.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!memory.valid())
        return Fault{Stage::catalogue, 0, errno};
    auto catalog_file = detail::regular(memory.get(), "archive.sqlite3");
    if (!catalog_file.valid())
        return Fault{Stage::catalogue};
    auto catalogue = detail::open_read(root + "/memory/archive.sqlite3", Stage::catalogue);
    if (auto* fault = std::get_if<Fault>(&catalogue))
        return *fault;
    auto db = std::get<sqlite::Database>(transfer::move(catalogue));
    auto binding = detail::committed(db.get());
    if (auto* fault = std::get_if<Fault>(&binding))
        return *fault;
    auto generation = std::get<std::string>(transfer::move(binding));
    p::Descriptor generations(::pal::native_v1::posix::open_at(
        memory.get(), "generations", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!generations.valid())
        return Fault{Stage::generation, 0, errno};
    p::Descriptor selected(::pal::native_v1::posix::open_at(
        generations.get(), generation.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!selected.valid())
        return Fault{Stage::generation, 0, errno};
    auto readers = detail::regular(selected.get(), "readers.lock");
    if (!readers.valid())
        return Fault{Stage::readers};
    if (::flock(readers.get(), LOCK_SH | LOCK_NB))
        return Fault{Stage::readers, 0, errno};
    auto source = detail::regular(selected.get(), "memory.sqlite3");
    if (!source.valid())
        return Fault{Stage::generation};
    auto opened = detail::open_read(root + "/memory/generations/" + generation + "/memory.sqlite3",
                                    Stage::generation);
    if (auto* fault = std::get_if<Fault>(&opened))
        return *fault;
    auto data = std::get<sqlite::Database>(transfer::move(opened));
    auto counts = detail::inventory(data.get(), maintenance);
    if (auto* fault = std::get_if<Fault>(&counts))
        return *fault;
    std::optional<std::string> migration;
    bool compatible = false;
    if (maintenance) {
        auto journal = detail::migration(memory.get());
        if (auto* fault = std::get_if<Fault>(&journal))
            return *fault;
        migration.emplace(std::get<std::string>(transfer::move(journal)));
    } else {
        auto profile = accepts_profile(db.get(), data.get(), generation, *transfer::move(target));
        if (auto* error = std::get_if<Fault>(&profile))
            return *error;
        compatible = std::get<bool>(profile);
    }
    if (!detail::same_entry(directory.get(), "memory", memory.get()) ||
        !detail::same_entry(memory.get(), "archive.sqlite3", catalog_file.get()) ||
        !detail::same_entry(memory.get(), "generations", generations.get()) ||
        !detail::same_entry(generations.get(), generation.c_str(), selected.get()) ||
        !detail::same_entry(selected.get(), "readers.lock", readers.get()) ||
        !detail::same_entry(selected.get(), "memory.sqlite3", source.get()))
        return Fault{Stage::generation, 0, ESTALE};
    std::optional<GenerationInventory> detached;
    detached.emplace(GenerationInventory{transfer::move(generation),
                                         std::get<Inventory>(transfer::move(counts)),
                                         transfer::move(migration), compatible});
    if (auto fault = detail::close_read(transfer::move(data)))
        return *fault;
    if (auto fault = detail::close_read(transfer::move(db)))
        return *fault;
    for (auto* fd :
         {&source, &readers, &selected, &generations, &catalog_file, &memory, &directory})
        if (auto error = fd->close())
            return Fault{Stage::close, 0, error};
    return *transfer::move(detached);
}
inline Outcome inspect(std::string root, p::Descriptor directory, config::RuntimeConfig config) {
    auto result = inspect_generation(transfer::move(root), transfer::move(directory), std::nullopt);
    if (auto* fault = std::get_if<Fault>(&result))
        return *fault;
    auto value = std::get<GenerationInventory>(transfer::move(result));
    auto identity = embedding_identity::from_configuration(transfer::move(config));
    if (!identity || !value.migration)
        return Fault{Stage::identity};
    return Snapshot{std::exchange(value.generation, {}), std::exchange(value.counts, {}),
                    *transfer::move(identity), std::exchange(*value.migration, {})};
}
}
