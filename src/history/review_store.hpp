#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <cstdint>
#include <concepts>
#include <limits>
#include <optional>
#include <string>
#include "../include/pal_native/thread_affinity.hpp"
#include <lease/lease.hpp>
#include <utility>
#include <variant>
#include <vector>
#define SM_DEF "review_store_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "review_operation_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::memory::review {
using Phase = jacquard::ReviewStorePhase;
using OperationPhase = jacquard::ReviewOperationPhase;
enum class Code {
    ok,
    invalid,
    busy,
    stale,
    missing,
    storage,
    read_only,
    exhausted,
    unavailable,
    foreign_owner
};
enum class Extent { not_applied, committed, rolled_back, unknown };
struct Status {
    Code code = Code::ok;
    int sqlite_code = 0, cleanup_code = 0;
    Extent extent = Extent::not_applied;
    [[nodiscard]] bool ok() const noexcept {
        return code == Code::ok;
    }
};
struct Open {
    std::string path;
    bool ephemeral = false, read_only = false, existing_only = false, create_review_schema = false;
};
struct Row {
    std::string batch, source_hash, state, updated_at;
};
struct Begin {
    std::uint64_t operation, sequence;
};
struct Inspect {
    std::uint64_t operation, sequence;
};
struct Enter {
    std::string request;
};
struct InspectOperation {
    std::string request;
};
struct Leave {
    std::uint64_t operation;
};
struct Close {};
struct Read {
    std::uint64_t ticket;
    std::string batch;
};
struct List {
    std::uint64_t ticket;
};
struct Insert {
    std::uint64_t ticket;
    Row row;
};
struct Save {
    std::uint64_t ticket;
    std::string batch, state, updated_at;
};
struct Finish {
    std::uint64_t ticket;
    bool commit;
};
using Command = std::variant<Begin, Read, List, Insert, Save, Finish, Inspect, Enter,
                             InspectOperation, Leave, Close>;
struct Reply {
    Status status{};
    std::uint64_t ticket = 0;
    std::vector<Row> rows{};
};
inline constexpr char schema[] =
    "CREATE TABLE IF NOT EXISTS memory_reviews ("
    " batch_id TEXT PRIMARY KEY, source_hash TEXT NOT NULL, state_json TEXT NOT NULL,"
    " updated_at TEXT NOT NULL)";
inline Status failure(int code, Extent extent) noexcept {
    auto primary = code & 0xff;
    return {primary == SQLITE_BUSY || primary == SQLITE_LOCKED ? Code::busy : Code::storage, code,
            0, extent};
}
inline Status failure(int code) noexcept {
    return failure(code, Extent::not_applied);
}

inline std::optional<Phase::State> target(Phase::State phase, Phase::Event event) noexcept {
    auto edges = Phase::edges();
    for (std::size_t i = 0; i < Phase::kNumEdges; ++i)
        if (edges[i].from == phase && edges[i].event == event)
            return edges[i].to;
    return {};
}

inline std::optional<OperationPhase::State> operation_target(OperationPhase::State phase,
                                                             OperationPhase::Event event) noexcept {
    auto edges = OperationPhase::edges();
    for (std::size_t i = 0; i < OperationPhase::kNumEdges; ++i)
        if (edges[i].from == phase && edges[i].event == event)
            return edges[i].to;
    return {};
}

// Only one owner thread opens, executes and closes statements. The on-disk
// schema and BEGIN IMMEDIATE isolation match the portable catalog. The
// state JSON is an opaque record here; the review domain owns its meaning.
class Store final {
    const ThreadAffinity owner_{};
    Phase::State phase_ = Phase::State::Idle;
    OperationPhase::State operation_phase_ = OperationPhase::State::Idle;
    std::uint64_t next_operation_ = 1, operation_ = 0, last_sequence_ = 0, active_sequence_ = 0;
    std::string request_;
    std::optional<Open> configuration_;
    sqlite::Database db_;
    std::uint64_t next_ = 1, active_ = 0;
    [[nodiscard]] bool on_owner() const noexcept {
        return owner_.here();
    }
    [[nodiscard]] bool exact(std::uint64_t ticket) const noexcept {
        return ticket && ticket == active_ && phase_ == Phase::State::Active && db_;
    }
    [[nodiscard]] bool exact_operation(std::uint64_t operation) const noexcept {
        return operation && operation == operation_ &&
               operation_phase_ == OperationPhase::State::Held;
    }
    static bool identity(std::string_view value) noexcept {
        return !value.empty() && value.find('\0') == value.npos;
    }
    static Status sql(sqlite3* db, char const* command) noexcept {
        auto code = sqlite3_exec(db, command, nullptr, nullptr, nullptr);
        return code == SQLITE_OK ? Status{} : failure(sqlite3_extended_errcode(db));
    }
    static std::variant<sqlite::Database, Status> open(Open value) {
        sqlite3* raw = nullptr;
        auto path = value.ephemeral ? ":memory:" : value.path.c_str();
        auto flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX |
                     (value.existing_only ? SQLITE_OPEN_NOFOLLOW : SQLITE_OPEN_CREATE);
        auto code = sqlite3_open_v2(path, &raw, flags, nullptr);
        sqlite::Database candidate(raw);
        if (code != SQLITE_OK)
            return failure(code);
        if (code = sqlite3_extended_result_codes(candidate.get(), 1); code != SQLITE_OK)
            return failure(code);
        if (code = sqlite3_busy_timeout(candidate.get(), 30000); code != SQLITE_OK)
            return failure(code);
        if (auto status = sql(candidate.get(), "PRAGMA foreign_keys=ON"); !status.ok())
            return status;
        return candidate;
    }
    static Status rollback(sqlite3* db, Status status, bool commit_attempted) noexcept {
        if (sqlite3_get_autocommit(db)) {
            status.extent = commit_attempted ? Extent::unknown : Extent::rolled_back;
            return status;
        }
        auto cleanup = sql(db, "ROLLBACK");
        if (cleanup.ok())
            status.extent = Extent::rolled_back;
        else {
            status.cleanup_code = cleanup.sqlite_code;
            status.extent = Extent::unknown;
        }
        return status;
    }
    static std::variant<sqlite::Statement, Status> prepare(sqlite3* db, char const* statement) {
        sqlite3_stmt* raw = nullptr;
        auto code = sqlite3_prepare_v2(db, statement, -1, &raw, nullptr);
        sqlite::Statement result(raw);
        if (code != SQLITE_OK)
            return failure(sqlite3_extended_errcode(db));
        return result;
    }
    static bool append_row(sqlite3_stmt* statement, std::vector<Row>* rows) {
        auto batch = sqlite::column_text(statement, 0), hash = sqlite::column_text(statement, 1),
             state = sqlite::column_text(statement, 2), updated = sqlite::column_text(statement, 3);
        if (!batch.valid || !hash.valid || !state.valid || !updated.valid || !batch.value ||
            !hash.value || !state.value || !updated.value)
            return false;
        rows->push_back({*transfer::move(batch).value, *transfer::move(hash).value,
                         *transfer::move(state).value, *transfer::move(updated).value});
        return true;
    }
    [[nodiscard]] Reply query(std::uint64_t ticket, char const* statement,
                              std::optional<std::string> batch) {
        auto prepared = prepare(db_.get(), statement);
        if (auto* error = std::get_if<Status>(&prepared))
            return {*error, ticket};
        auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
        if (batch) {
            auto code = sqlite::bind_text(stmt.get(), 1, *batch);
            if (code != SQLITE_OK)
                return {failure(code), ticket};
        }
        Reply result{{}, ticket};
        for (;;) {
            auto code = sqlite3_step(stmt.get());
            if (code == SQLITE_DONE) {
                if (batch && result.rows.empty())
                    result.status.code = Code::missing;
                return result;
            }
            if (code != SQLITE_ROW)
                return {failure(sqlite3_extended_errcode(db_.get())), ticket};
            if (!append_row(stmt.get(), &result.rows))
                return {{Code::invalid}, ticket};
        }
    }
    [[nodiscard]] Reply mutate(std::uint64_t ticket, char const* statement,
                               std::vector<std::string> fields) {
        auto prepared = prepare(db_.get(), statement);
        if (auto* error = std::get_if<Status>(&prepared))
            return {*error, ticket};
        auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
        int at = 1;
        for (auto field = fields.cbegin(); field != fields.cend(); ++field)
            if (auto code = sqlite::bind_text(stmt.get(), at++, *field); code != SQLITE_OK)
                return {failure(code), ticket};
        if (sqlite3_step(stmt.get()) != SQLITE_DONE)
            return {failure(sqlite3_extended_errcode(db_.get())), ticket};
        if (sqlite3_changes(db_.get()) != 1)
            return {{Code::missing}, ticket};
        return {{}, ticket};
    }

  public:
    Store() = default;
    Store(Store const&) = delete;
    Store& operator=(Store const&) = delete;
    [[nodiscard]] Status configure(Open value) {
        if (!on_owner())
            return {Code::foreign_owner};
        if (operation_phase_ != OperationPhase::State::Idle || configuration_ ||
            (!value.ephemeral && !identity(value.path)) || (value.ephemeral && !value.path.empty()))
            return {Code::invalid};
        if (value.read_only)
            return {Code::read_only};
        auto opened = open(value);
        if (auto* error = std::get_if<Status>(&opened))
            return *error;
        auto candidate = std::get<sqlite::Database>(transfer::move(opened));
        if (value.existing_only && !value.create_review_schema) {
            auto query = prepare(candidate.get(),
                                 "SELECT type FROM sqlite_schema WHERE name='memory_reviews'");
            if (auto* error = std::get_if<Status>(&query))
                return *error;
            auto statement = std::get<sqlite::Statement>(transfer::move(query));
            auto code = sqlite3_step(statement.get());
            if (code == SQLITE_DONE)
                return {Code::missing};
            if (code != SQLITE_ROW)
                return failure(code);
            auto type = sqlite::column_text(statement.get(), 0);
            if (!type.valid || type.value != "table")
                return {Code::invalid};
            if (code = sqlite3_step(statement.get()); code != SQLITE_DONE)
                return failure(code);
        } else {
            if (auto status = sql(candidate.get(), "BEGIN IMMEDIATE"); !status.ok())
                return status;
            if (auto status = sql(candidate.get(), schema); !status.ok())
                return rollback(candidate.get(), status, false);
            if (auto status = sql(candidate.get(), "COMMIT"); !status.ok())
                return rollback(candidate.get(), status, true);
        }
        if (value.ephemeral)
            lease::access::make_rw(db_).assign(transfer::move(candidate));
        configuration_.emplace(transfer::move(value));
        return {};
    }
    [[nodiscard]] Reply apply(Enter value) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!configuration_ || operation_phase_ == OperationPhase::State::Closed)
            return {{Code::unavailable}};
        if (!identity(value.request) || value.request.size() > 128)
            return {{Code::invalid}};
        auto next = operation_target(operation_phase_, OperationPhase::Event::Enter);
        if (!next || active_ || operation_)
            return {{Code::busy}};
        if (next_operation_ == std::numeric_limits<std::uint64_t>::max())
            return {{Code::exhausted}};
        operation_ = next_operation_++;
        request_.assign(transfer::move(value).request);
        last_sequence_ = 0;
        operation_phase_ = *next;
        return {{}, operation_};
    }
    [[nodiscard]] Reply apply(InspectOperation value) const {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!identity(value.request))
            return {{Code::invalid}};
        return {{}, operation_ && value.request == request_ ? operation_ : 0};
    }
    [[nodiscard]] Reply apply(Leave value) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!exact_operation(value.operation))
            return {{Code::stale}};
        if (active_)
            return {{Code::busy}};
        auto next = operation_target(operation_phase_, OperationPhase::Event::Leave);
        if (!next)
            return {{Code::invalid}};
        last_sequence_ = 0;
        operation_ = 0;
        request_.clear();
        operation_phase_ = *next;
        return {{}, value.operation};
    }
    [[nodiscard]] Reply apply(Close) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (operation_phase_ == OperationPhase::State::Closed)
            return {};
        if (active_ || operation_)
            return {{Code::busy}};
        auto next = operation_target(operation_phase_, OperationPhase::Event::Close);
        if (!next)
            return {{Code::invalid}};
        db_.reset();
        configuration_.reset();
        operation_phase_ = *next;
        return {};
    }
    [[nodiscard]] Reply apply(Begin value) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!configuration_)
            return {{Code::unavailable}};
        if (!exact_operation(value.operation) || !value.sequence ||
            value.sequence <= last_sequence_)
            return {{Code::stale}};
        auto next = target(phase_, Phase::Event::Begin);
        if (!next || active_)
            return {{Code::busy}};
        // Every attempted sequence is unique within the held operation.
        // Failed admission is not a justification to reuse a prior identity.
        last_sequence_ = value.sequence;
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {{Code::exhausted}};
        if (!configuration_->ephemeral) {
            auto opened = open(*configuration_);
            if (auto* error = std::get_if<Status>(&opened))
                return {*error};
            lease::access::make_rw(db_).assign(std::get<sqlite::Database>(transfer::move(opened)));
        }
        if (!db_)
            return {{Code::unavailable}};
        if (auto status = sql(db_.get(), "BEGIN IMMEDIATE"); !status.ok()) {
            if (!configuration_->ephemeral)
                db_.reset();
            return {status};
        }
        active_ = next_++;
        active_sequence_ = value.sequence;
        phase_ = *next;
        return {{}, active_};
    }
    [[nodiscard]] Reply apply(Read value) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!exact(value.ticket))
            return {{Code::stale}};
        if (!identity(value.batch))
            return {{Code::invalid}, value.ticket};
        return query(
            value.ticket,
            "SELECT batch_id,source_hash,state_json,updated_at FROM memory_reviews WHERE batch_id=?1",
            std::exchange(value.batch, {}));
    }
    [[nodiscard]] Reply apply(List value) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!exact(value.ticket))
            return {{Code::stale}};
        return query(
            value.ticket,
            "SELECT batch_id,source_hash,state_json,updated_at FROM memory_reviews ORDER BY updated_at DESC",
            {});
    }
    [[nodiscard]] Reply apply(Insert value) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!exact(value.ticket))
            return {{Code::stale}};
        auto* row = &value.row;
        if (!identity(row->batch) || !identity(row->source_hash) || row->state.empty() ||
            !identity(row->updated_at))
            return {{Code::invalid}, value.ticket};
        return mutate(value.ticket, "INSERT INTO memory_reviews VALUES (?1,?2,?3,?4)",
                      {std::exchange(row->batch, {}), std::exchange(row->source_hash, {}),
                       std::exchange(row->state, {}), std::exchange(row->updated_at, {})});
    }
    [[nodiscard]] Reply apply(Save value) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!exact(value.ticket))
            return {{Code::stale}};
        if (!identity(value.batch) || value.state.empty() || !identity(value.updated_at))
            return {{Code::invalid}, value.ticket};
        return mutate(value.ticket,
                      "UPDATE memory_reviews SET state_json=?1,updated_at=?2 WHERE batch_id=?3",
                      {std::exchange(value.state, {}), std::exchange(value.updated_at, {}),
                       std::exchange(value.batch, {})});
    }
    [[nodiscard]] Reply apply(Finish value) {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!exact(value.ticket))
            return {{Code::stale}};
        auto event = value.commit ? Phase::Event::Commit : Phase::Event::Abort;
        auto next = target(phase_, event);
        if (!next)
            return {{Code::invalid}, value.ticket};
        auto observed = sql(db_.get(), value.commit ? "COMMIT" : "ROLLBACK");
        auto status = observed.ok() ? observed : rollback(db_.get(), observed, value.commit);
        if (observed.ok())
            status.extent = value.commit ? Extent::committed : Extent::rolled_back;
        if (status.extent == Extent::unknown) {
            // No new transaction may hide an unproven cleanup.
            db_.reset();
            configuration_.reset();
        } else if (!configuration_->ephemeral)
            db_.reset();
        active_sequence_ = 0;
        active_ = 0;
        phase_ = *next;
        return {status, value.ticket};
    }
    [[nodiscard]] Reply apply(Inspect value) const {
        if (!on_owner())
            return {{Code::foreign_owner}};
        if (!exact_operation(value.operation))
            return {{Code::stale}};
        return {{}, value.sequence && value.sequence == active_sequence_ ? active_ : 0};
    }
    [[nodiscard]] Status apply(Open value) {
        return configure(transfer::move(value));
    }
    template <std::same_as<Command> Payload> [[nodiscard]] Reply apply(Payload value) {
        return std::visit([this](auto item) { return this->apply(transfer::move(item)); },
                          transfer::move(value));
    }
};
}
