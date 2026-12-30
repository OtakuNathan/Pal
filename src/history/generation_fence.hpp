#pragma once
#include "../include/pal_native/transfer.hpp"
#include "generation_data.hpp"
#define SM_DEF "generation_fence_phase.inc"
#include <jacquard/machine.hpp>

namespace pal::native_v1::memory::active_fence {
struct Phase final : jacquard::GenerationFencePhase::Machine<Phase> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(Phase::validate_rulebook());
enum class Stage {
    complete,
    input,
    lease,
    catalogue,
    stale,
    guard,
    guard_commit,
    marker,
    catalogue_commit,
    compensation,
    cleanup
};
using Extent = fence::Extent;
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0, compensation_error = 0;
    Extent guard = Extent::not_applied, catalogue = Extent::not_applied,
           restored = Extent::not_applied;
    bool held = false;
    std::string generation;
};
namespace detail {
using catalogue::detail::exec;
using metadata::detail::statement;
using metadata::detail::done;
inline int begin(sqlite3* db) {
    auto code = sqlite3_busy_timeout(db, 250);
    if (code != SQLITE_OK)
        return code;
    if (code = exec(db, "BEGIN IMMEDIATE"); code != SQLITE_OK)
        return code;
    return sqlite3_busy_timeout(db, 0);
}
inline int change_guard(sqlite3* db, bool writable) {
    auto before = sqlite3_total_changes(db);
    auto code = exec(
        db, writable
                ? "UPDATE memory_generation_guard SET writable=1 WHERE singleton=1 AND writable=0"
                : "UPDATE memory_generation_guard SET writable=0 WHERE singleton=1 AND writable=1");
    if (code != SQLITE_OK)
        return code;
    if (sqlite3_changes(db) != 1 || sqlite3_total_changes(db) != before + 1)
        return SQLITE_CORRUPT;
    auto state = fence::detail::guard_state(db);
    if (auto* error = std::get_if<int>(&state))
        return *error;
    return std::get<std::optional<bool>>(state) == writable ? SQLITE_OK : SQLITE_CORRUPT;
}
inline int marker(sqlite3* db, std::string id, bool freeze) {
    auto prepared =
        statement(db,
                  freeze ? "INSERT INTO memory_settings VALUES('frozen_generation',?1)"
                         : "DELETE FROM memory_settings WHERE key='frozen_generation' AND value=?1",
                  transfer::move(id));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto before = sqlite3_total_changes(db);
    auto code = done(stmt.get());
    if (code != SQLITE_OK)
        return code;
    return sqlite3_changes(db) == 1 && sqlite3_total_changes(db) == before + 1 ? SQLITE_OK
                                                                               : SQLITE_CORRUPT;
}
inline void rollback(sqlite3* db, Extent* extent, Receipt* result, bool committing, bool mutating) {
    if (!db)
        return;
    if (sqlite3_get_autocommit(db)) {
        if (committing)
            *extent = Extent::unknown;
        return;
    }
    auto code = exec(db, "ROLLBACK");
    if (code != SQLITE_OK) {
        if (mutating)
            *extent = Extent::unknown;
        if (!result->cleanup)
            result->cleanup = code;
    }
}
inline std::variant<bool, int> selected(sqlite3* db, std::string id, bool frozen) {
    // Native catalogue admission has already checked the full registered head.
    auto head = catalogue::detail::observed_head(db);
    if (auto* error = std::get_if<int>(&head))
        return *error;
    auto current = std::get<std::optional<std::string>>(transfer::move(head));
    auto value = fence::detail::select(db);
    if (auto* error = std::get_if<int>(&value))
        return *error;
    auto row = std::get<fence::detail::Selection>(transfer::move(value));
    if (row.generation != id || row.frozen != frozen || (!row.retired && current != id) ||
        (!frozen && row.retired))
        return SQLITE_CONSTRAINT;
    return row.retired;
}
}
class Owner final {
    Phase phase_;
    data::detail::Files files_;
    std::string root_, id_;
    bool valid_;
    Receipt operation(bool freeze) {
        using namespace detail;
        struct Operation {
            Owner* owner;
            bool freeze;
            Receipt result{};

            metadata::detail::Connection cat{};
            sqlite::Database guard{};
            bool guard_commit = false, catalogue_commit = false, guard_mutation = false,
                 catalogue_mutation = false;
            int compensate() {
                auto code = begin(cat.db.get());
                if (code != SQLITE_OK)
                    return code;
                auto current = selected(cat.db.get(), owner->id_, false);
                if (auto* error = std::get_if<int>(&current))
                    return *error;
                if (code = begin(guard.get()); code != SQLITE_OK)
                    return code;
                auto observed = fence::detail::guard_state(guard.get());
                if (auto* error = std::get_if<int>(&observed))
                    return *error;
                if (std::get<std::optional<bool>>(observed) != false)
                    return SQLITE_CONSTRAINT;
                if (code = change_guard(guard.get(), true); code != SQLITE_OK)
                    return code;
                auto final = exec(guard.get(), "COMMIT");
                if (final != SQLITE_OK) {
                    rollback(guard.get(), &result.restored, &result, true, true);
                    return final;
                }
                result.restored = Extent::committed;
                return exec(cat.db.get(), "ROLLBACK");
            }
            Receipt settle(Stage stage, int system, int sqlite_code) {
                result.stage = stage;
                result.system = system;
                result.sqlite = sqlite_code;
                if (stage != Stage::complete) {
                    rollback(guard.get(), &result.guard, &result, guard_commit, guard_mutation);
                    rollback(cat.db.get(), &result.catalogue, &result, catalogue_commit,
                             catalogue_mutation);
                    // A failed marker write with a confirmed rollback can undo the
                    // already committed guard only while the exact writer lease and
                    // catalogue head are still admitted. Unknown commits never retry.
                    if (freeze && result.guard == Extent::committed &&
                        result.catalogue == Extent::not_applied && !result.cleanup && cat.db &&
                        guard) {

                        result.compensation_error = compensate();
                        rollback(guard.get(), &result.restored, &result, false, true);
                        rollback(cat.db.get(), &result.catalogue, &result, false, false);
                    }
                }
                for (auto* db : {&guard, &cat.db})
                    if (auto error = generation::detail::close(&*db); error && !result.cleanup)
                        result.cleanup = error;
                for (auto* fd : {&cat.directory, &cat.root})
                    if (auto error = fd->close(); error && !result.cleanup)
                        result.cleanup = error;
                if (result.cleanup && result.stage == Stage::complete)
                    result.stage = Stage::cleanup;
                if (result.stage == Stage::complete && freeze) {
                    if (!owner->phase_.dispatch<Phase::Event::Acquire>())
                        result.stage = Stage::cleanup;
                    else {
                        result.held = true;
                        return std::exchange(result, {});
                    }
                }
                if (auto error = owner->files_.close(); error && !result.cleanup)
                    result.cleanup = error;
                if (result.cleanup && result.stage == Stage::complete)
                    result.stage = Stage::cleanup;
                if (result.stage == Stage::complete) {
                    if (!owner->phase_.dispatch<Phase::Event::Release>())
                        result.stage = Stage::cleanup;
                } else if (!owner->phase_.dispatch<Phase::Event::Abandon>())
                    result.stage = Stage::cleanup;
                return std::exchange(result, {});
            }
            Receipt execute() {
                result.generation.assign(owner->id_);
                if (!cat.open(owner->root_, true))
                    return settle(Stage::catalogue, cat.system, cat.code);
                auto raw = cat.db.get();
                auto code = begin(raw);
                if (code != SQLITE_OK)
                    return settle(Stage::catalogue, 0, code);
                auto selection = selected(raw, owner->id_, !freeze);
                if (auto* error = std::get_if<int>(&selection))
                    return settle(Stage::stale, 0, *error);
                bool retired = std::get<bool>(selection);
                auto opened = data::detail::open(owner->files_.path, false);
                if (auto* error = std::get_if<int>(&opened))
                    return settle(Stage::guard, 0, *error);
                {
                    auto owned = std::get<sqlite::Database>(transfer::move(opened));
                    guard.reset(owned.release());
                }
                if (code = begin(guard.get()); code != SQLITE_OK)
                    return settle(Stage::guard, 0, code);
                auto observed = fence::detail::guard_state(guard.get());
                if (auto* error = std::get_if<int>(&observed))
                    return settle(Stage::guard, 0, *error);
                auto writable = std::get<std::optional<bool>>(observed);
                if (!writable || (freeze && !*writable) || (retired && *writable))
                    return settle(Stage::guard, 0, SQLITE_CONSTRAINT);
                bool change = freeze || (!retired && !*writable);
                if (change) {
                    guard_mutation = true;
                    if (code = change_guard(guard.get(), !freeze); code != SQLITE_OK)
                        return settle(Stage::guard, 0, code);
                }
                guard_commit = change;
                if (code = exec(guard.get(), "COMMIT"); code != SQLITE_OK)
                    return settle(Stage::guard_commit, 0, code);
                guard_commit = false;
                if (change)
                    result.guard = Extent::committed;
                catalogue_mutation = true;
                if (code = marker(raw, owner->id_, freeze); code != SQLITE_OK)
                    return settle(Stage::marker, 0, code);
                if (freeze) {
                    auto verified = selected(raw, owner->id_, true);
                    if (auto* error = std::get_if<int>(&verified))
                        return settle(Stage::marker, 0, *error);
                    if (std::get<bool>(verified))
                        return settle(Stage::marker, 0, SQLITE_CORRUPT);
                } else {
                    auto verified = fence::detail::select(raw);
                    if (auto* error = std::get_if<int>(&verified))
                        return settle(Stage::marker, 0, *error);
                    if (std::get<fence::detail::Selection>(verified).frozen)
                        return settle(Stage::marker, 0, SQLITE_CORRUPT);
                }
                catalogue_commit = true;
                if (code = exec(raw, "COMMIT"); code != SQLITE_OK)
                    return settle(Stage::catalogue_commit, 0, code);
                result.catalogue = Extent::committed;
                return settle(Stage::complete, 0, 0);
            }
        };
        return Operation{this, freeze}.execute();
    }

  public:
    explicit Owner(unsigned version) : valid_(version == 1) {}
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    ~Owner() {
        files_.close();
    } // No implicit thaw on destruction.
    Receipt acquire(std::string root, std::string id) {
        if (!valid_ || phase_.state() != Phase::State::Idle || root.empty() ||
            root.find('\0') != root.npos || !fence::detail::name(id))
            return {Stage::input,
                    EINVAL,
                    0,
                    0,
                    0,
                    Extent::not_applied,
                    Extent::not_applied,
                    Extent::not_applied,
                    false,
                    transfer::move(id)};
        root_.assign(transfer::move(root));
        id_.assign(transfer::move(id));
        int error = files_.open(root_, id_, false);
        if (!error)
            error = files_.target_lock(false);
        if (error) {
            Receipt result{};
            result.stage = Stage::lease;
            result.system = error;
            result.generation.assign(id_);
            result.cleanup = files_.close();
            if (!phase_.dispatch<Phase::Event::Abandon>())
                result.stage = Stage::cleanup;
            return result;
        }
        return operation(true);
    }
    [[nodiscard]] bool owns(std::string_view root, std::string_view generation) const noexcept {
        return phase_.state() == Phase::State::Held && files_.writer.valid() &&
               files_.reader.valid() && root_ == root && id_ == generation;
    }
    Receipt release() {
        if (phase_.state() != Phase::State::Held)
            return {Stage::input,        EINVAL, 0,  0, 0, Extent::not_applied, Extent::not_applied,
                    Extent::not_applied, false,  id_};
        return operation(false);
    }
};
}
