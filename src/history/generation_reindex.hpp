#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "generation_fence.hpp"
#include "generation_seal.hpp"
#include "generation_retention.hpp"
#include "embedding_coverage.hpp"

namespace pal::native_v1::memory::reindex {
enum class Stage {
    complete,
    input,
    fence,
    lease,
    open,
    begin,
    verify,
    seal,
    write,
    commit,
    release,
    cleanup
};
using Extent = generation::Extent;
enum class Verification { content_only, embedding_complete };
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent candidate = Extent::not_applied, catalogue = Extent::not_applied;
    std::optional<active_fence::Receipt> acquired, released;
    std::string generation, table;
};
namespace detail {
using metadata::detail::statement;
using metadata::detail::done;
using catalogue::detail::exec;
inline int profile_matches(sqlite3* db, metadata::Profile expected) {
    auto prepared =
        statement(db, "SELECT profile_json FROM memory_embedding_space WHERE singleton=1");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code != SQLITE_ROW)
        return code == SQLITE_DONE ? SQLITE_NOTFOUND : code;
    auto profile = sqlite::column_text(stmt.get(), 0);
    if (!profile.valid || !profile.value)
        return SQLITE_CORRUPT;
    if (code = done(stmt.get()); code != SQLITE_OK)
        return code;
    auto parsed = metadata::detail::parse_profile(db, std::exchange(*profile.value, {}));
    if (auto* error = std::get_if<int>(&parsed))
        return *error;
    return std::get<metadata::Profile>(transfer::move(parsed)) == expected ? SQLITE_OK
                                                                           : SQLITE_CONSTRAINT;
}
inline int validate_content(std::string source, std::string target, Receipt* result) {
    // Source and candidate are already protected by their respective
    // physical writer exclusions, independently of the Python repository.
    data::Receipt old_proof, new_proof;
    for (auto item : {std::pair{transfer::move(source), &old_proof},
                      std::pair{transfer::move(target), &new_proof}}) {
        auto opened = data::detail::open(std::exchange(item.first, {}), true);
        if (auto* error = std::get_if<int>(&opened))
            return *error;
        auto db = std::get<sqlite::Database>(transfer::move(opened));
        auto code = exec(db.get(), "BEGIN");
        if (code == SQLITE_OK)
            code = data::detail::digest(db.get(), &*item.second);
        if (!sqlite3_get_autocommit(db.get())) {
            auto rollback = exec(db.get(), "ROLLBACK");
            if (rollback != SQLITE_OK && !result->cleanup)
                result->cleanup = rollback;
        }
        if (auto error = generation::detail::close(&db); error && !result->cleanup)
            result->cleanup = error;
        if (code != SQLITE_OK) {
            result->table.assign(item.second->table);
            return code;
        }
        if (result->cleanup)
            return SQLITE_IOERR;
    }
    return old_proof.digest == new_proof.digest ? SQLITE_OK : SQLITE_CONSTRAINT;
}
struct Publication {
    Receipt result;
    active_fence::Owner fence{1};
    generation::detail::Candidate target;
    metadata::detail::Connection catalogue;
    bool mutating = false, committing = false, held = false;
    Receipt finish(Stage stage, int system, int code) {
        result.stage = stage;
        result.system = system;
        result.sqlite = code;
        if (catalogue.db) {
            auto db = catalogue.db.get();
            if (!sqlite3_get_autocommit(db)) {
                auto error = exec(db, "ROLLBACK");
                if (error != SQLITE_OK) {
                    if (mutating)
                        result.catalogue = Extent::unknown;
                    if (!result.cleanup)
                        result.cleanup = error;
                }
            } else if (committing && stage != Stage::complete)
                result.catalogue = Extent::unknown;
            if (auto error = generation::detail::close(&catalogue.db); error && !result.cleanup)
                result.cleanup = error;
        }
        for (auto* descriptor : {&catalogue.directory, &catalogue.root})
            if (auto error = descriptor->close(); error && !result.cleanup)
                result.cleanup = error;
        if (auto error = target.close(); error && !result.cleanup)
            result.cleanup = error;
        // Confirmed non-publication restores the exact source. A committed
        // publication retires it. Unknown publication or unresolved physical
        // cleanup leaves the durable marker for explicit recovery.
        if (held && result.catalogue != Extent::unknown && !result.cleanup) {
            result.released.emplace(fence.release());
            if (result.released->stage != active_fence::Stage::complete &&
                result.stage == Stage::complete)
                result.stage = Stage::release;
        }
        if (result.cleanup && result.stage == Stage::complete)
            result.stage = Stage::cleanup;
        return std::exchange(result, {});
    }
    Receipt run(std::string root, std::string source, std::string candidate, std::string profile,
                std::string stamp, Verification verification) {
        result.generation.assign(candidate);
        if (root.empty() || !metadata::detail::text(root) ||
            !catalogue::detail::identifier(source) || !catalogue::detail::identifier(candidate) ||
            source == candidate || stamp.empty() || !metadata::detail::text(stamp) ||
            profile.empty())
            return finish(Stage::input, EINVAL, 0);
        result.acquired.emplace(fence.acquire(root, source));
        if (result.acquired->stage != active_fence::Stage::complete || !result.acquired->held)
            return finish(Stage::fence, 0, 0);
        held = true;
        if (auto error = target.open(root, candidate))
            return finish(Stage::open, error, 0);
        if (auto error = target.lock())
            return finish(Stage::lease, error, 0);
        if (!catalogue.open(root, true))
            return finish(Stage::open, catalogue.system, catalogue.code);
        auto db = catalogue.db.get();
        auto code = retention::detail::begin(db, true);
        if (code != SQLITE_OK)
            return finish(Stage::begin, 0, code);
        auto current = active_fence::detail::selected(db, source, true);
        if (auto* error = std::get_if<int>(&current))
            return finish(Stage::verify, 0, *error);
        if (std::get<bool>(current))
            return finish(Stage::verify, 0, SQLITE_CONSTRAINT);
        if (code = data::detail::registered(db, candidate, true); code != SQLITE_OK)
            return finish(Stage::verify, 0, code);
        auto binding = metadata::detail::read_binding(db, source);
        if (auto* error = std::get_if<int>(&binding))
            return finish(Stage::verify, 0, *error);
        auto prior = std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
        if (!prior)
            return finish(Stage::verify, 0, SQLITE_NOTFOUND);
        auto parsed = metadata::detail::parse_profile(db, profile);
        if (auto* error = std::get_if<int>(&parsed))
            return finish(Stage::verify, 0, *error);
        auto expected = std::get<metadata::Profile>(transfer::move(parsed));
        auto opened = data::detail::open(target.path, true);
        if (auto* error = std::get_if<int>(&opened))
            return finish(Stage::open, 0, *error);
        auto target_db = std::get<sqlite::Database>(transfer::move(opened));
        code = profile_matches(target_db.get(), expected);
        if (code == SQLITE_OK && verification == Verification::embedding_complete) {
            auto proof = embedding_coverage::verify(target_db.get(), transfer::move(expected));
            if (auto* failed = std::get_if<int>(&proof)) {
                code = *failed;
                result.table.assign("memory_embedding_vec");
            }
        }
        if (auto error = generation::detail::close(&target_db); error && !result.cleanup)
            result.cleanup = error;
        if (code != SQLITE_OK || result.cleanup)
            return finish(Stage::verify, 0, code);
        if (code = validate_content(root + "/memory/generations/" + source + "/memory.sqlite3",
                                    target.path, &result);
            code != SQLITE_OK)
            return finish(Stage::verify, 0, code);
        auto sealed = generation::detail::seal_locked(&target, true);
        result.candidate = sealed.candidate;
        if (sealed.cleanup && !result.cleanup)
            result.cleanup = sealed.cleanup;
        if (sealed.stage != generation::Stage::complete)
            return finish(Stage::seal, sealed.system, sealed.sqlite);
        using retention::detail::write;
        mutating = true;
        if (code = write(
                db,
                "UPDATE generations SET published_at=?1 WHERE generation_id=?2 AND published_at IS NULL AND retired_at IS NULL AND collected=0",
                {stamp, candidate});
            code != SQLITE_OK)
            return finish(Stage::write, 0, code);
        if (code = write(
                db,
                "UPDATE generations SET retired_at=?1 WHERE generation_id=?2 AND retired_at IS NULL AND collected=0",
                {stamp, source});
            code != SQLITE_OK)
            return finish(Stage::write, 0, code);
        if (code = write(db, "INSERT INTO generation_bindings VALUES(?1,?2,?3)",
                         {candidate, prior->provider, profile});
            code != SQLITE_OK)
            return finish(Stage::write, 0, code);
        if (code = write(
                db,
                "UPDATE memory_head SET generation_id=?1 WHERE singleton=1 AND generation_id=?2",
                {candidate, source});
            code != SQLITE_OK)
            return finish(Stage::write, 0, code);
        auto verified = catalogue::detail::observed_head(db);
        if (auto* error = std::get_if<int>(&verified))
            return finish(Stage::write, 0, *error);
        if (std::get<std::optional<std::string>>(verified) != candidate)
            return finish(Stage::write, 0, SQLITE_CORRUPT);
        auto claimed = metadata::detail::read_binding(db, candidate);
        if (auto* error = std::get_if<int>(&claimed))
            return finish(Stage::write, 0, *error);
        auto actual = std::get<std::optional<metadata::detail::Binding>>(transfer::move(claimed));
        if (!actual || actual->provider != prior->provider || actual->json != profile)
            return finish(Stage::write, 0, SQLITE_CORRUPT);
        committing = true;
        if (code = exec(db, "COMMIT"); code != SQLITE_OK)
            return finish(Stage::commit, 0, code);
        result.catalogue = Extent::committed;
        committing = false;
        return finish(Stage::complete, 0, 0);
    }
};
}
inline Receipt publish(std::string root, std::string source, std::string candidate,
                       std::string profile, std::string stamp, Verification verification) {
    return detail::Publication{}.run(transfer::move(root), transfer::move(source),
                                     transfer::move(candidate), transfer::move(profile),
                                     transfer::move(stamp), verification);
}
inline Receipt publish(std::string root, std::string source, std::string candidate,
                       std::string profile, std::string stamp) {
    return publish(transfer::move(root), transfer::move(source), transfer::move(candidate),
                   transfer::move(profile), transfer::move(stamp), Verification::content_only);
}

}
