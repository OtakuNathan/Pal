#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "l3_inventory.hpp"
#include "memory_swap_store.hpp"

namespace pal::native_v1::memory::l3_inventory {
// Local status uses the same durable job decoder and one read transaction
// for the row, head and provider. No migration owner is started.
inline Outcome swap_status(std::string root, p::Descriptor directory, SwapStatusQuery query) {
    if ((query.action != SwapControl::inspect && query.action != SwapControl::pause) ||
        !catalogue::detail::identifier(query.job_id))
        return Fault{Stage::swap_job, SQLITE_MISUSE};
    p::Descriptor memory(::pal::native_v1::posix::open_at(
        directory.get(), "memory", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!memory.valid())
        return Fault{Stage::catalogue, 0, errno};
    auto catalog_file = detail::regular(memory.get(), "archive.sqlite3");
    if (!catalog_file.valid())
        return Fault{Stage::catalogue};
    const bool pausing = query.action == SwapControl::pause;
    if (pausing && query.stamp.empty())
        return Fault{Stage::swap_job, SQLITE_MISUSE};
    auto open = [pausing, root = transfer::move(root)]() -> std::variant<sqlite::Database, Fault> {
        // This read runs on the storage lane, not the resident. A bounded
        // SQLite read admission tolerates the background catalogue commit/WAL
        // transition without turning an ordinary status poll into a failure.
        if (!pausing)
            return detail::open_read(root + "/memory/archive.sqlite3", Stage::catalogue, 250);
        sqlite3* raw = nullptr;
        int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX;
#ifdef SQLITE_OPEN_NOFOLLOW
        flags |= SQLITE_OPEN_NOFOLLOW;
#endif
        auto code =
            sqlite3_open_v2((root + "/memory/archive.sqlite3").c_str(), &raw, flags, nullptr);
        sqlite::Database db(raw);
        if (code != SQLITE_OK)
            return Fault{Stage::catalogue, code};
        if (code = sqlite3_busy_timeout(raw, 0); code != SQLITE_OK)
            return Fault{Stage::catalogue, code};
        if (code = sqlite3_exec(raw, "PRAGMA foreign_keys=ON; BEGIN IMMEDIATE;", nullptr, nullptr,
                                nullptr);
            code != SQLITE_OK)
            return Fault{Stage::catalogue, code};
        return db;
    };
    auto opened = open();
    if (auto* fault = std::get_if<Fault>(&opened))
        return *fault;
    struct Transaction {
        sqlite::Database db;
        bool pausing, possible_write = false, committed = false;
        Outcome fail(Fault fault) {
            if (pausing && db) {
                if (!sqlite3_get_autocommit(db.get())) {
                    auto rollback = sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr);
                    if (rollback != SQLITE_OK) {
                        fault.cleanup = rollback;
                        if (possible_write)
                            fault.extent = p::Extent::unknown;
                    }
                } else if (committed)
                    fault.extent = p::Extent::committed;
                else if (possible_write)
                    fault.extent = p::Extent::unknown;
                if (auto cleanup = generation::detail::close(&db); cleanup && !fault.cleanup)
                    fault.cleanup = cleanup;
            }
            return fault;
        }
    } tx{std::get<sqlite::Database>(transfer::move(opened)), pausing};
    auto exact_scope = [directory = directory.get(), memory = memory.get(),
                        catalog_file = catalog_file.get()] {
        return detail::same_entry(directory, "memory", memory) &&
               detail::same_entry(memory, "archive.sqlite3", catalog_file);
    };
    if (!exact_scope())
        return tx.fail({Stage::catalogue, 0, ESTALE});
    auto binding = detail::committed_binding(tx.db.get());
    if (auto* fault = std::get_if<Fault>(&binding))
        return tx.fail(*fault);
    auto loaded = swap::detail::read_job(tx.db.get(), std::exchange(query.job_id, {}), true);
    if (auto* error = std::get_if<int>(&loaded))
        return tx.fail({Stage::swap_job, *error});
    auto job = std::get<std::optional<swap::detail::Job>>(transfer::move(loaded));
    if (!job)
        return tx.fail({Stage::swap_job, SQLITE_NOTFOUND});
    // The configuration response uses bounded MsgPack scalars. Refuse
    // out-of-range integer lexemes instead of silently rounding them.
    struct ExactNumbers final {
        bool refused = false;
        bool null() {
            return true;
        }
        bool boolean(bool) {
            return true;
        }
        bool number_integer(std::int64_t) {
            return true;
        }
        bool number_unsigned(std::uint64_t) {
            return true;
        }
        bool number_float(double, std::string_view lexical) {
            refused = lexical.find_first_of(".eE") == lexical.npos;
            return !refused;
        }
        bool string(std::string) {
            return true;
        }
        bool start_object(std::size_t) {
            return true;
        }
        bool key(std::string) {
            return true;
        }
        bool end_object() {
            return true;
        }
        bool start_array(std::size_t) {
            return true;
        }
        bool end_array() {
            return true;
        }
        ir::Status error() const noexcept {
            if (refused)
                return ir::Error{ir::ErrorKind::schema,
                                 "memory job number exceeds local presentation range"};
            return {};
        }
    } exact;
    if (!std::holds_alternative<ir::JsonObjectMembers>(
            ir::split_json_object_strict(job->original)) ||
        ir::scan_json(job->original, lease::access::make_rw(exact)))
        return tx.fail({Stage::swap_job, SQLITE_CORRUPT});
    bool changed = false;
    if (pausing) {
        tx.possible_write = true;
        auto paused = swap::detail::pause_loaded(tx.db.get(), *std::exchange(job, {}),
                                                 transfer::move(query).stamp);
        if (auto* error = std::get_if<int>(&paused))
            return tx.fail({Stage::swap_job, *error});
        auto value = std::get<swap::detail::PausedJob>(transfer::move(paused));
        changed = value.changed;
        tx.possible_write = changed;
        job.emplace(transfer::move(value).job);
    }
    auto selected = std::get<ProviderSnapshot>(transfer::move(binding));
    auto generation = std::exchange(selected.generation, {});
    auto activated = generation == job->candidate;
    auto failed = !job->value["error"].get_ptr<const std::string*>()->empty();
    auto response = SwapStatusSnapshot{std::exchange(job->original, {}),
                                       transfer::move(generation),
                                       transfer::move(selected).provider,
                                       activated,
                                       failed,
                                       changed,
                                       std::exchange(job->id, {})};
    if (!exact_scope())
        return tx.fail({Stage::catalogue, 0, ESTALE});
    if (pausing) {
        auto code = sqlite3_exec(tx.db.get(), "COMMIT", nullptr, nullptr, nullptr);
        if (code != SQLITE_OK)
            return tx.fail({Stage::swap_job, code});
        tx.committed = changed;
        if (auto cleanup = generation::detail::close(&tx.db); cleanup)
            return Fault{Stage::close, cleanup, 0, 0,
                         tx.committed ? p::Extent::committed : p::Extent::not_applied};
    } else if (auto fault = detail::close_read(std::exchange(tx.db, {})))
        return *fault;
    for (auto* fd : {&catalog_file, &memory, &directory})
        if (auto error = fd->close())
            return Fault{Stage::close, 0, error, 0,
                         tx.committed ? p::Extent::committed : p::Extent::not_applied};
    return response;
}
}
