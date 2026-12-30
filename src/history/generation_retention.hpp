#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/drain.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "generation_data.hpp"
#include "l3_provider_id.hpp"
#include <chrono>
#define SM_DEF "generation_pin_phase.inc"
#include <jacquard/machine.hpp>

namespace pal::native_v1::memory::retention {
using Phase = jacquard::GenerationPinPhase;
using State = Phase::State;
using Event = Phase::Event;
enum class Operation : unsigned { pin, release, pinned };
enum class Stage {
    complete,
    input,
    open,
    begin,
    read,
    retired,
    write,
    commit,
    lease,
    remove,
    cleanup
};
enum class Extent { not_applied, committed, unknown };
struct PinReceipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent extent = Extent::not_applied;
    std::string generation;
};
// Passive role Memory binding only. No acquisition, release or workflow
// scheduling is performed by this read transaction.
struct RoleBindingReceipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent extent = Extent::not_applied;
    std::string generation, provider;
};
struct Cutoff {
    std::int64_t micros;
};
struct CollectReceipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent extent = Extent::not_applied;
    std::vector<std::string> collected, removed;
    std::string partial;
};
namespace detail {
using catalogue::detail::exec;
using metadata::detail::statement;
using metadata::detail::done;
using catalogue::detail::identifier;
using persistence::Descriptor;
inline std::optional<State> transition(State state, Event event) {
    auto edges = Phase::edges();
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == state && edges[i].event == event)
            return edges[i].to;
    return {};
}
struct Pin {
    State state = State::Absent;
    std::string generation;
};
inline std::variant<Pin, int> read_pin(sqlite3* db, std::string workflow) {
    auto prepared =
        statement(db, "SELECT generation_id,released FROM workflow_pins WHERE workflow_id=?1",
                  transfer::move(workflow));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return Pin{};
    if (code != SQLITE_ROW)
        return code;
    auto generation = sqlite::column_text(stmt.get(), 0);
    auto released = sqlite3_column_int64(stmt.get(), 1);
    if (!generation.valid || !generation.value || !identifier(*generation.value) ||
        sqlite3_column_type(stmt.get(), 1) != SQLITE_INTEGER || (released != 0 && released != 1))
        return SQLITE_CORRUPT;
    if (code = done(stmt.get()); code != SQLITE_OK)
        return code;
    return Pin{released ? State::Released : State::Live, std::exchange(*generation.value, {})};
}
inline int write(sqlite3* db, char const* sql, std::initializer_list<std::string_view> values,
                 bool zero_ok) {
    auto prepared = statement(db, sql);
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    if (static_cast<int>(values.size()) != sqlite3_bind_parameter_count(stmt.get()))
        return SQLITE_MISUSE;
    int at = 1;
    for (auto value : values)
        if (auto code = sqlite::bind_text(stmt.get(), at++, value); code != SQLITE_OK)
            return code;
    auto before = sqlite3_total_changes(db);
    auto code = done(stmt.get());
    if (code != SQLITE_OK)
        return code;
    auto changed = sqlite3_changes(db);
    if (changed != 1 && !(zero_ok && changed == 0))
        return SQLITE_CONSTRAINT;
    return sqlite3_total_changes(db) - before == changed ? SQLITE_OK : SQLITE_CORRUPT;
}
inline int write(sqlite3* db, char const* sql, std::initializer_list<std::string_view> values) {
    return write(db, sql, transfer::move(values), false);
}

template <class Receipt>
void close_catalog(metadata::detail::Connection* connection, Receipt* result, bool committing,
                   bool mutating) {
    if (connection->db) {
        auto raw = connection->db.get();
        if (!sqlite3_get_autocommit(raw)) {
            auto code = exec(raw, "ROLLBACK");
            if (code != SQLITE_OK) {
                if (mutating)
                    result->extent = Extent::unknown;
                if (!result->cleanup)
                    result->cleanup = code;
            }
        } else if (committing && result->stage != Stage::complete)
            result->extent = Extent::unknown;
        if (auto error = generation::detail::close(&connection->db); error && !result->cleanup)
            result->cleanup = error;
    }
    for (auto* fd : {&connection->directory, &connection->root})
        if (auto error = fd->close(); error && !result->cleanup)
            result->cleanup = error;
    if (result->cleanup && result->stage == Stage::complete)
        result->stage = Stage::cleanup;
}
inline int begin(sqlite3* db, bool write) {
    auto code = exec(db, write ? "BEGIN IMMEDIATE" : "BEGIN");
    if (code != SQLITE_OK || !write)
        return code;
    return sqlite3_busy_timeout(db, 0);
}
inline std::variant<bool, int> exists(sqlite3* db, char const* sql, std::string key) {
    auto prepared = statement(db, sql, transfer::move(key));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return false;
    if (code != SQLITE_ROW)
        return code;
    if (code = done(stmt.get()); code != SQLITE_OK)
        return code;
    return true;
}
}
inline RoleBindingReceipt read_role_binding(std::string root, std::string workflow) {
    using namespace detail;
    struct Transaction {
        metadata::detail::Connection connection;
        RoleBindingReceipt result;
        RoleBindingReceipt finish(Stage stage, int system, int code) {
            result.stage = stage;
            result.system = system;
            result.sqlite = code;
            close_catalog(&connection, &result, false, false);
            if (result.stage != Stage::complete) {
                result.generation.clear();
                result.provider.clear();
            }
            return std::exchange(result, {});
        }
        RoleBindingReceipt execute(std::string root, std::string workflow) {
            if (root.empty() || root.find('\0') != root.npos || workflow.empty() ||
                workflow.find('\0') != workflow.npos)
                return finish(Stage::input, EINVAL, 0);
            if (!connection.open(transfer::move(root), false))
                return finish(Stage::open, connection.system, connection.code);
            auto db = connection.db.get();
            auto code = begin(db, false);
            if (code != SQLITE_OK)
                return finish(Stage::begin, 0, code);
            auto observed = read_pin(db, transfer::move(workflow));
            if (auto* error = std::get_if<int>(&observed))
                return finish(Stage::read, 0, *error);
            auto pin = std::get<Pin>(transfer::move(observed));
            if (pin.state != State::Live)
                return finish(Stage::read, 0, SQLITE_NOTFOUND);
            {
                auto query = statement(
                    db,
                    "SELECT g.published_at,g.collected,b.provider_id FROM generations g "
                    "JOIN generation_bindings b ON b.generation_id=g.generation_id WHERE g.generation_id=?1",
                    pin.generation);
                if (auto* error = std::get_if<int>(&query))
                    return finish(Stage::read, 0, *error);
                auto stmt = std::get<sqlite::Statement>(transfer::move(query));
                code = sqlite3_step(stmt.get());
                if (code == SQLITE_ROW) {
                    auto published = sqlite::column_text(stmt.get(), 0),
                         provider = sqlite::column_text(stmt.get(), 2);
                    if (!published.valid || !published.value || published.value->empty() ||
                        sqlite3_column_type(stmt.get(), 1) != SQLITE_INTEGER ||
                        sqlite3_column_int64(stmt.get(), 1) != 0 || !provider.valid ||
                        !provider.value || !memory::valid_provider_id(*provider.value))
                        code = SQLITE_CORRUPT;
                    else {
                        result.provider.assign(std::exchange(*provider.value, {}));
                        code = done(stmt.get());
                    }
                } else if (code == SQLITE_DONE)
                    code = SQLITE_NOTFOUND;
                if (code != SQLITE_OK) {
                    // Finalize the statement before closing its connection below.
                    stmt.reset();
                    return finish(Stage::read, 0, code);
                }
            }
            result.generation.assign(transfer::move(pin).generation);
            return finish(Stage::complete, 0, 0);
        }
    };
    return Transaction{}.execute(transfer::move(root), transfer::move(workflow));
}
inline PinReceipt pin_operation(std::string root, unsigned op, std::string workflow, bool managed,
                                std::string stamp) {
    using namespace detail;
    struct Transaction {
        metadata::detail::Connection connection;
        PinReceipt result;
        bool committing = false, mutating = false;
        PinReceipt finish(Stage stage, int system, int code) {
            result.stage = stage;
            result.system = system;
            result.sqlite = code;
            close_catalog(&connection, &result, committing, mutating);
            return std::exchange(result, {});
        }
        PinReceipt execute(std::string root, unsigned op, std::string workflow, bool managed,
                           std::string stamp) {
            if (root.empty() || root.find('\0') != root.npos ||
                op > static_cast<unsigned>(Operation::pinned))
                return finish(Stage::input, EINVAL, 0);
            auto operation = static_cast<Operation>(op);
            if (operation == Operation::pin &&
                (workflow.empty() || stamp.empty() || stamp.find('\0') != stamp.npos))
                return finish(Stage::input, EINVAL, 0);
            bool writable = operation != Operation::pinned;
            if (!connection.open(transfer::move(root), writable))
                return finish(Stage::open, connection.system, connection.code);
            auto raw = connection.db.get();
            auto code = begin(raw, writable);
            if (code != SQLITE_OK)
                return finish(Stage::begin, 0, code);
            auto observed = read_pin(raw, workflow);
            if (auto* error = std::get_if<int>(&observed))
                return finish(Stage::read, 0, *error);
            auto old = std::get<Pin>(transfer::move(observed));
            if (operation == Operation::pinned) {
                if (old.state != State::Live)
                    return finish(Stage::read, 0, SQLITE_NOTFOUND);
                if (code = data::detail::registered(raw, old.generation, false); code != SQLITE_OK)
                    return finish(Stage::read, 0, code);
                result.generation.assign(std::exchange(old.generation, {}));
                return finish(Stage::complete, 0, 0);
            }
            auto target = transition(old.state,
                                     operation == Operation::pin ? Event::Acquire : Event::Release);
            if (!target)
                return finish(Stage::retired, 0, SQLITE_CONSTRAINT);
            if (operation == Operation::pin) {
                if (old.state == State::Absent) {
                    auto head = catalogue::detail::observed_head(raw);
                    if (auto* error = std::get_if<int>(&head))
                        return finish(Stage::read, 0, *error);
                    auto current = std::get<std::optional<std::string>>(transfer::move(head));
                    if (!current)
                        return finish(Stage::read, 0, SQLITE_NOTFOUND);
                    result.generation.assign(*transfer::move(current));
                } else {
                    if (code = data::detail::registered(raw, old.generation, false);
                        code != SQLITE_OK)
                        return finish(Stage::read, 0, code);
                    result.generation.assign(old.generation);
                }
                if (managed) {
                    mutating = true;
                    if (code = write(raw, "INSERT OR IGNORE INTO workflow_memory_owners VALUES(?1)",
                                     {workflow}, true);
                        code != SQLITE_OK)
                        return finish(Stage::write, 0, code);
                    auto owner = exists(
                        raw, "SELECT 1 FROM workflow_memory_owners WHERE workflow_id=?1", workflow);
                    if (auto* error = std::get_if<int>(&owner))
                        return finish(Stage::write, 0, *error);
                    if (!std::get<bool>(owner))
                        return finish(Stage::write, 0, SQLITE_CORRUPT);
                }
                if (old.state == State::Absent) {
                    mutating = true;
                    if (code = write(raw, "INSERT INTO workflow_pins VALUES(?1,?2,0,?3)",
                                     {workflow, result.generation, stamp});
                        code != SQLITE_OK)
                        return finish(Stage::write, 0, code);
                }
            } else if (old.state == State::Live) {
                mutating = true;
                if (code = write(
                        raw,
                        "UPDATE workflow_pins SET released=1 WHERE workflow_id=?1 AND released=0",
                        {workflow});
                    code != SQLITE_OK)
                    return finish(Stage::write, 0, code);
            }
            auto verified = read_pin(raw, workflow);
            if (auto* error = std::get_if<int>(&verified))
                return finish(Stage::write, 0, *error);
            auto row = std::get<Pin>(transfer::move(verified));
            if (row.state != *target ||
                (operation == Operation::pin && row.generation != result.generation) ||
                (operation == Operation::release && row.generation != old.generation))
                return finish(Stage::write, 0, SQLITE_CORRUPT);
            committing = true;
            if (code = exec(raw, "COMMIT"); code != SQLITE_OK)
                return finish(Stage::commit, 0, code);
            result.extent = Extent::committed;
            committing = false;
            return finish(Stage::complete, 0, 0);
        }
    };
    return Transaction{}.execute(transfer::move(root), op, transfer::move(workflow), managed,
                                 transfer::move(stamp));
}
namespace detail {
inline std::optional<std::int64_t> iso_micros(std::string_view value) {
    // Persisted catalogue timestamps use aware ISO-8601, including the
    // original Python microsecond precision and arbitrary UTC offsets.
    auto digits = [value](std::size_t pos, std::size_t count) -> std::optional<int> {
        if (pos + count > value.size())
            return {};
        int result = 0;
        for (auto c : value.substr(pos, count)) {
            if (c < '0' || c > '9')
                return {};
            result = result * 10 + c - '0';
        }
        return result;
    };
    if (value.size() < 20 || value[4] != '-' || value[7] != '-' ||
        (value[10] != 'T' && value[10] != ' ') || value[13] != ':' || value[16] != ':')
        return {};
    auto year = digits(0, 4), month = digits(5, 2), day = digits(8, 2), hour = digits(11, 2),
         minute = digits(14, 2), second = digits(17, 2);
    if (!year || !*year || !month || !day || !hour || *hour >= 24 || !minute || *minute >= 60 ||
        !second || *second >= 60)
        return {};
    using namespace std::chrono;
    year_month_day date{std::chrono::year(*year), std::chrono::month(static_cast<unsigned>(*month)),
                        std::chrono::day(static_cast<unsigned>(*day))};
    if (!date.ok())
        return {};
    std::size_t at = 19;
    auto fraction = [at = &at, value]() -> std::optional<std::int64_t> {
        if (*at >= value.size() || (value[*at] != '.' && value[*at] != ','))
            return std::int64_t{0};
        ++*at;
        auto start = *at;
        std::int64_t micros = 0;
        unsigned count = 0;
        while (*at < value.size() && value[*at] >= '0' && value[*at] <= '9') {
            if (count < 6) {
                micros = micros * 10 + (value[*at] - '0');
                ++count;
            }
            ++*at;
        }
        if (*at == start)
            return {};
        while (count++ < 6)
            micros *= 10;
        return micros;
    };
    auto micro = fraction();
    if (!micro || at >= value.size())
        return {};
    std::int64_t offset = 0;
    if (value[at] == 'Z')
        ++at;
    else {
        if (value[at] != '+' && value[at] != '-')
            return {};
        bool negative = value[at++] == '-';
        auto h = digits(at, 2);
        if (!h || *h >= 24)
            return {};
        at += 2;
        if (at < value.size() && value[at] == ':')
            ++at;
        auto m = digits(at, 2);
        if (!m || *m >= 60)
            return {};
        at += 2;
        int seconds = 0;
        if (at < value.size() && (value[at] == ':' || (value[at] >= '0' && value[at] <= '9'))) {
            if (value[at] == ':')
                ++at;
            auto s = digits(at, 2);
            if (!s || *s >= 60)
                return {};
            seconds = *s;
            at += 2;
        }
        auto fraction_offset = fraction();
        if (!fraction_offset)
            return {};
        offset = (std::int64_t(*h) * 3600 + *m * 60 + seconds) * 1000000 + *fraction_offset;
        if (negative)
            offset = -offset;
    }
    if (at != value.size())
        return {};
    constexpr std::int64_t day_micros = 86400ll * 1000000;
    return sys_days(date).time_since_epoch().count() * day_micros +
           (std::int64_t(*hour) * 3600 + *minute * 60 + *second) * 1000000 + *micro - offset;
}
struct GenerationRow {
    std::string id, created;
    std::optional<std::string> published, retired;
    bool collected;
};
inline std::variant<std::vector<GenerationRow>, int> generations(sqlite3* db) {
    std::vector<GenerationRow> rows;
    bool first = true;
    for (
        auto sql :
        {"SELECT generation_id,created_at,published_at,retired_at,collected FROM generations WHERE published_at IS NOT NULL ORDER BY published_at DESC",
         "SELECT generation_id,created_at,published_at,retired_at,collected FROM generations WHERE published_at IS NULL"}) {
        bool published = first;
        first = false;
        unsigned keep = published ? 2 : 0;
        auto prepared = statement(db, sql);
        if (auto* error = std::get_if<int>(&prepared))
            return *error;
        auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
        int code;
        for (;;) {
            code = sqlite3_step(stmt.get());
            if (code != SQLITE_ROW)
                break;
            if (keep) {
                --keep;
                continue;
            }
            auto id = sqlite::column_text(stmt.get(), 0),
                 created = sqlite::column_text(stmt.get(), 1),
                 stamp = sqlite::column_text(stmt.get(), 2),
                 retired = sqlite::column_text(stmt.get(), 3);
            auto collected = sqlite3_column_int64(stmt.get(), 4);
            if (!id.valid || !id.value || !identifier(*id.value) || !created.valid ||
                !created.value || !stamp.valid || !retired.valid ||
                sqlite3_column_type(stmt.get(), 4) != SQLITE_INTEGER ||
                (collected != 0 && collected != 1))
                return SQLITE_CORRUPT;
            auto* entry = &rows.emplace_back();
            entry->id.assign(std::exchange(*id.value, {}));
            entry->created.assign(std::exchange(*created.value, {}));
            if (stamp.value)
                entry->published.emplace(std::exchange(*stamp.value, {}));
            if (retired.value)
                entry->retired.emplace(std::exchange(*retired.value, {}));
            entry->collected = collected != 0;
        }
        if (code != SQLITE_DONE)
            return code;
    }
    return rows;
}
inline std::variant<std::set<std::string>, int> migrations(sqlite3* db) {
    std::set<std::string> result;
    auto table = statement(db, "SELECT type FROM sqlite_master WHERE name='memory_swap_jobs'");
    if (auto* error = std::get_if<int>(&table))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(table));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return result;
    if (code != SQLITE_ROW)
        return code;
    auto kind = sqlite::column_text(stmt.get(), 0);
    if (!kind.valid || kind.value != "table")
        return SQLITE_CORRUPT;
    if (code = done(stmt.get()); code != SQLITE_OK)
        return code;
    stmt.reset();
    auto prepared = statement(
        db,
        "SELECT source_generation,candidate_generation FROM memory_swap_jobs WHERE phase NOT IN ('complete','superseded')");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto jobs = std::get<sqlite::Statement>(transfer::move(prepared));
    for (code = sqlite3_step(jobs.get()); code == SQLITE_ROW; code = sqlite3_step(jobs.get()))
        for (int i = 0; i < 2; ++i) {
            auto name = sqlite::column_text(jobs.get(), i);
            if (!name.valid || !name.value)
                return SQLITE_CORRUPT;
            result.insert(std::exchange(*name.value, {}));
        }
    if (code != SQLITE_DONE)
        return code;
    return result;
}
inline bool same_inode(int parent, char const* name, int fd) noexcept {
    struct stat held{}, named{};
    return ::fstat(fd, &held) == 0 && ::fstatat(parent, name, &named, AT_SYMLINK_NOFOLLOW) == 0 &&
           held.st_dev == named.st_dev && held.st_ino == named.st_ino;
}
inline int remove_contents(int directory, dev_t device, bool top, bool* changed) {
    auto fd = ::pal::native_v1::posix::open_at(directory, ".",
                                               O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return errno;
    auto* entries = ::fdopendir(fd);
    if (!entries) {
        auto error = errno;
        ::close(fd);
        return error;
    }
    int error = 0;
    for (;;) {
        errno = 0;
        auto* entry = ::readdir(entries);
        if (!entry) {
            error = errno;
            break;
        }
        auto name = std::string_view(entry->d_name);
        if (name == "." || name == ".." ||
            (top && (name == "readers.lock" || name == "writer.lock")))
            continue;
        struct stat info{};
        if (::fstatat(directory, entry->d_name, &info, AT_SYMLINK_NOFOLLOW)) {
            error = errno;
            break;
        }
        if (S_ISDIR(info.st_mode)) {
            if (info.st_dev != device) {
                error = EXDEV;
                break;
            }
            Descriptor child(::pal::native_v1::posix::open_at(
                directory, entry->d_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
            if (!child.valid()) {
                error = errno;
                break;
            }
            if (!same_inode(directory, entry->d_name, child.get())) {
                error = ESTALE;
                break;
            }
            if (error = remove_contents(child.get(), device, false, changed); error)
                break;
            if (!same_inode(directory, entry->d_name, child.get())) {
                error = ESTALE;
                break;
            }
            if (::unlinkat(directory, entry->d_name, AT_REMOVEDIR)) {
                error = errno;
                break;
            }
            *changed = true;
            if (error = child.close(); error)
                break;
        } else {
            // Symlinks are entries, never traversed. No path outside the
            // exact selected generation participates in physical collection.
            if (::unlinkat(directory, entry->d_name, 0)) {
                error = errno;
                break;
            }
            *changed = true;
        }
    }
    if (::closedir(entries) && !error)
        error = errno;
    return error;
}
}
inline CollectReceipt collect(std::string root, Cutoff cutoff) {
    using namespace detail;
    struct Transaction {
        CollectReceipt result;
        metadata::detail::Connection connection;
        Descriptor directory;
        bool committing = false, mutating = false;
        CollectReceipt finish(Stage stage, int system, int code) {
            result.stage = stage;
            result.system = system;
            result.sqlite = code;
            if (auto error = directory.close(); error && !result.cleanup)
                result.cleanup = error;
            close_catalog(&connection, &result, committing, mutating);
            return std::exchange(result, {});
        }
        CollectReceipt finish(Stage stage, int system) {
            return finish(transfer::move(stage), system, 0);
        }

        CollectReceipt execute(std::string root, Cutoff cutoff) {
            if (root.empty() || root.find('\0') != root.npos)
                return finish(Stage::input, EINVAL);
            if (!connection.open(transfer::move(root), true))
                return finish(Stage::open, connection.system, connection.code);
            auto db = connection.db.get();
            auto code = begin(db, true);
            if (code != SQLITE_OK)
                return finish(Stage::begin, 0, code);
            auto head = catalogue::detail::observed_head(db);
            if (auto* error = std::get_if<int>(&head))
                return finish(Stage::read, 0, *error);
            auto current = std::get<std::optional<std::string>>(transfer::move(head));
            if (!current)
                return finish(Stage::read, 0, SQLITE_NOTFOUND);
            auto jobs = migrations(db);
            if (auto* error = std::get_if<int>(&jobs))
                return finish(Stage::read, 0, *error);
            auto protected_ids = std::get<std::set<std::string>>(transfer::move(jobs));
            auto rows = generations(db);
            if (auto* error = std::get_if<int>(&rows))
                return finish(Stage::read, 0, *error);
            // Also protect an outstanding fence marker from a collection pass
            // before its explicit abandoned-owner recovery has reconciled it.
            auto frozen = fence::detail::select(db);
            if (auto* error = std::get_if<int>(&frozen))
                return finish(Stage::read, 0, *error);
            auto selection = std::get<fence::detail::Selection>(transfer::move(frozen));
            if (selection.frozen)
                protected_ids.insert(std::exchange(selection.generation, {}));
            directory.reset(Descriptor(
                ::pal::native_v1::posix::open_at(connection.directory.get(), "generations",
                                                 O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
            if (!directory.valid())
                return finish(Stage::open, errno);
            std::vector<std::string> marked;
            for (auto row :
                 transfer::Drain{std::get<std::vector<GenerationRow>>(transfer::move(rows))}) {
                if (row.collected || row.id == *current || protected_ids.contains(row.id))
                    continue;
                auto stamp =
                    row.retired && !row.retired->empty()
                        ? row.retired
                        : (!row.published ? std::optional<std::string>{row.created} : std::nullopt);
                if (!stamp)
                    continue;
                auto retired = iso_micros(*stamp);
                if (!retired)
                    return finish(Stage::read, 0, SQLITE_CORRUPT);
                if (*retired > cutoff.micros)
                    continue;
                auto pinned = exists(
                    db, "SELECT 1 FROM workflow_pins WHERE generation_id=?1 AND released=0 LIMIT 1",
                    row.id);
                if (auto* error = std::get_if<int>(&pinned))
                    return finish(Stage::read, 0, *error);
                if (std::get<bool>(pinned))
                    continue;
                data::detail::Files files;
                files.directory.reset(Descriptor(::pal::native_v1::posix::open_at(
                    directory.get(), row.id.c_str(),
                    O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
                if (!files.directory.valid()) {
                    if (errno != ENOENT)
                        return finish(Stage::open, errno);
                    // A previous pass may have removed the directory but failed before
                    // fsync or the catalogue commit. Prove durable absence before marking.
                    if (::fsync(directory.get()))
                        return finish(Stage::remove, errno);
                } else {
                    auto error = files.target_lock(true);
                    if (error) {
                        auto cleanup = files.close();
                        if (cleanup) {
                            result.cleanup = cleanup;
                            return finish(Stage::lease, error);
                        }
                        if (error == EAGAIN || error == EWOULDBLOCK)
                            continue;
                        return finish(Stage::lease, error);
                    }
                    struct stat info{}, parent{};
                    if (::fstat(files.directory.get(), &info) ||
                        ::fstat(directory.get(), &parent)) {
                        error = errno;
                        result.cleanup = files.close();
                        return finish(Stage::remove, error);
                    }
                    if (info.st_dev != parent.st_dev ||
                        !same_inode(directory.get(), row.id.c_str(), files.directory.get())) {
                        result.cleanup = files.close();
                        return finish(Stage::remove, ESTALE);
                    }
                    bool changed = false;
                    error = remove_contents(files.directory.get(), info.st_dev, true, &changed);
                    if (!error) {
                        for (auto item : {std::pair{"writer.lock", files.writer.get()},
                                          std::pair{"readers.lock", files.reader.get()}}) {
                            if (!same_inode(files.directory.get(), item.first, item.second)) {
                                error = ESTALE;
                                break;
                            }
                            if (::unlinkat(files.directory.get(), item.first, 0)) {
                                error = errno;
                                break;
                            }
                            changed = true;
                        }
                    }
                    if (!error) {
                        if (!same_inode(directory.get(), row.id.c_str(), files.directory.get()))
                            error = ESTALE;
                        else if (::unlinkat(directory.get(), row.id.c_str(), AT_REMOVEDIR))
                            error = errno;
                        else {
                            result.removed.push_back(row.id);
                            changed = false;
                            if (::fsync(directory.get()))
                                error = errno;
                        }
                    }
                    auto cleanup = files.close();
                    if (cleanup && !result.cleanup)
                        result.cleanup = cleanup;
                    if (error || cleanup) {
                        if (changed)
                            result.partial.assign(row.id);
                        return finish(Stage::remove, error);
                    }
                }
                mutating = true;
                if (code = write(
                        db,
                        "UPDATE generations SET collected=1 WHERE generation_id=?1 AND collected=0",
                        {row.id});
                    code != SQLITE_OK)
                    return finish(Stage::write, 0, code);
                marked.push_back(std::exchange(row.id, {}));
            }
            committing = true;
            if (code = exec(db, "COMMIT"); code != SQLITE_OK)
                return finish(Stage::commit, 0, code);
            result.extent = Extent::committed;
            committing = false;
            result.collected.assign(std::make_move_iterator(marked.begin()),
                                    std::make_move_iterator(marked.end()));
            return finish(Stage::complete, 0, 0);
        }
    };
    return Transaction{}.execute(transfer::move(root), transfer::move(cutoff));
}

// The token holds only local data handles and the physical reader lock.
// No SQLite read transaction survives acquire; each subsequent reader can
// observe a new catalogue snapshot. Abandonment releases handles only.
class ReadLease {
    metadata::detail::Connection catalogue_;
    data::detail::Files files_;
    sqlite::Database generation_;
    std::string identity_;
    unsigned version_;
    PinReceipt cleanup(PinReceipt result) {
        if (generation_) {
            if (auto error = generation::detail::close(&generation_); error && !result.cleanup)
                result.cleanup = error;
        }
        if (auto error = files_.close(); error && !result.cleanup)
            result.cleanup = error;
        detail::close_catalog(&catalogue_, &result, false, false);
        identity_.clear();
        return result;
    }

  public:
    explicit ReadLease(unsigned version) : version_(version) {}
    ReadLease(ReadLease const&) = delete;
    ReadLease& operator=(ReadLease const&) = delete;
    ~ReadLease() {
        cleanup({});
    }
    PinReceipt acquire(std::string root, std::string workflow) {
        using namespace detail;
        if (!identity_.empty())
            return {Stage::input, EBUSY, 0, 0, Extent::not_applied, {}};
        auto fail = [this](Stage stage, int system, int code) {
            return cleanup({stage, system, code, 0, Extent::not_applied, {}});
        };
        if (version_ != 1 || root.empty() || root.find('\0') != root.npos)
            return fail(Stage::input, EINVAL, 0);
        catalogue_.system = 0;
        catalogue_.code = 0;
        if (!catalogue_.open(root, true))
            return fail(Stage::open, catalogue_.system, catalogue_.code);
        auto raw = catalogue_.db.get();
        auto code = exec(raw, "PRAGMA query_only=ON");
        if (code != SQLITE_OK)
            return fail(Stage::open, 0, code);
        auto observed = read_pin(raw, workflow);
        if (auto* error = std::get_if<int>(&observed))
            return fail(Stage::read, 0, *error);
        auto pin = std::get<Pin>(transfer::move(observed));
        if (pin.state != State::Live)
            return fail(Stage::read, 0, SQLITE_NOTFOUND);
        if (code = data::detail::registered(raw, pin.generation, false); code != SQLITE_OK)
            return fail(Stage::read, 0, code);
        if (auto error = files_.open(transfer::move(root), pin.generation, false))
            return fail(Stage::open, error, 0);
        if (auto error = files_.source_lock())
            return fail(Stage::lease, error, 0);
        auto recheck = read_pin(raw, transfer::move(workflow));
        if (auto* error = std::get_if<int>(&recheck))
            return fail(Stage::read, 0, *error);
        auto verified = std::get<Pin>(transfer::move(recheck));
        if (verified.state != State::Live || verified.generation != pin.generation)
            return fail(Stage::read, 0, SQLITE_NOTFOUND);
        auto opened = data::detail::open(files_.path, false);
        if (auto* error = std::get_if<int>(&opened))
            return fail(Stage::open, 0, *error);
        {
            auto owned = std::get<sqlite::Database>(transfer::move(opened));
            generation_.reset(owned.release());
        }
        auto db = generation_.get();
        if (code = exec(db, "PRAGMA query_only=ON"); code != SQLITE_OK)
            return fail(Stage::open, 0, code);
        if (code = exec(db, "SELECT 1 FROM sqlite_schema LIMIT 1"); code != SQLITE_OK)
            return fail(Stage::read, 0, code);
        if (!sqlite3_get_autocommit(raw) || !sqlite3_get_autocommit(db))
            return fail(Stage::read, 0, SQLITE_MISUSE);
        identity_.assign(transfer::move(pin).generation);
        PinReceipt result;
        result.generation.assign(identity_);
        return result;
    }
    PinReceipt release() {
        if (identity_.empty())
            return {Stage::input, EINVAL, 0, 0, Extent::not_applied, {}};
        PinReceipt result;
        result.generation.assign(identity_);
        return cleanup(transfer::move(result));
    }
};
}
