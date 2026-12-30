#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "memory_reviewed_candidate.hpp"

namespace pal::native_v1::memory::publication {
enum class Stage {
    complete,
    input,
    fence,
    admission,
    candidate,
    profile,
    source_proof,
    candidate_proof,
    archive,
    inventory,
    seal,
    settlement,
    cleanup
};
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    swap::Receipt admission{}, settlement{};
    std::optional<data::Receipt> source{}, candidate{};
    std::optional<generation::Receipt> seal{};
    std::string job;
};
namespace detail {
using namespace precommit::detail;
inline std::variant<bool, int> indexes_ready(sqlite3* db) {
    auto prepared = metadata::detail::statement(
        db,
        "SELECT 1 FROM memory_embeddings WHERE index_status IN ('pending','stale','failed') AND "
        "(document_id IN (SELECT 'fact:' || fact_id FROM memory_facts WHERE lifecycle='active') OR "
        "document_id IN (SELECT 'case:' || case_id FROM memory_cases WHERE lifecycle='active')) LIMIT 1");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return true;
    if (code != SQLITE_ROW)
        return code;
    if (code = metadata::detail::done(stmt.get()); code != SQLITE_OK)
        return code;
    return false;
}
inline bool valid_rows(Json const* rows) {
    if (!rows->is_array())
        return false;
    for (auto row = (*rows).cbegin(); row != (*rows).cend(); ++row)
        if (!row->is_array() || row->size() != 6 || !(*row)[0].is_string() ||
            !(*row)[1].is_number_integer() || !(*row)[2].is_string() || !(*row)[3].is_string() ||
            !(*row)[4].is_string() || !((*row)[5].is_null() || (*row)[5].is_string()))
            return false;
    return true;
}
}
// One exclusive candidate lease spans the final proof, seal and catalogue
// commit. The lexical adapter contributes text, never readiness or proof.
namespace detail {
inline bool valid_review(lease::access::shared_access<ReviewedCandidate const> review) {
    auto digest = [](std::string_view value) {
        return value.size() == 64 &&
               value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
    };
    return identifier(review->run) && digest(review->source_digest) &&
           digest(review->candidate_digest) && text(review->report);
}
inline Receipt publish_verified(
    std::string root, std::string id, std::string source, std::string candidate,
    std::string lexical_rows, std::string stamp,
    std::optional<lease::access::shared_access<active_fence::Owner const>> fence_access,
    std::string expected, std::optional<ReviewedCandidate> review) {
    struct Publication {
        generation::detail::Candidate target;
        sqlite::Database db;
        int cleanup = 0;
        std::optional<swap::Receipt> admission, settlement;
        std::optional<data::Receipt> source, candidate;
        std::optional<generation::Receipt> seal;
        std::string job;
        Receipt finish(Stage stage, int system, int code) {
            if (auto error = generation::detail::close(&db); error && !cleanup)
                cleanup = error;
            if (auto error = target.close(); error && !cleanup)
                cleanup = error;
            if (cleanup && stage == Stage::complete)
                stage = Stage::cleanup;
            return {stage,
                    system,
                    code,
                    cleanup,
                    std::exchange(admission, {}).value_or(swap::Receipt{}),
                    std::exchange(settlement, {}).value_or(swap::Receipt{}),
                    std::exchange(source, {}),
                    std::exchange(candidate, {}),
                    std::exchange(seal, {}),
                    std::exchange(job, {})};
        }
        Receipt finish(Stage stage) {
            return finish(transfer::move(stage), 0, 0);
        }

    } result;
    if (root.empty() || !text(root) || !identifier(id) || !identifier(source) ||
        !identifier(candidate) || source == candidate || stamp.empty() || !text(stamp))
        return result.finish(Stage::input);
    auto rows = Json::parse(lexical_rows, nullptr, false);
    if (!valid_rows(&rows))
        return result.finish(Stage::input);
    if (!fence_access || !(*fence_access)->owns(root, source))
        return result.finish(Stage::fence);
    constexpr auto action = precommit::Action::publish;
    auto projection = [id, source, candidate, review = &review](sqlite3* catalog,
                                                                std::string previous) -> Result {
        if (!*review)
            return admit(catalog, action, id, source, candidate, transfer::move(previous));
        auto projected = reviewed_projection(catalog, id, source, candidate,
                                             lease::access::make_ro(std::as_const(**review)));
        if (auto* row = std::get_if<Job>(&projected);
            row && !previous.empty() && row->original != previous)
            return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
        return projected;
    };
    if (review && !valid_review(lease::access::make_ro(std::as_const(*review))))
        return result.finish(Stage::input);
    result.admission.emplace(transaction(root, false, [projection, expected](sqlite3* catalog) {
        return projection(catalog, expected);
    }));
    if (!ok(&*result.admission, false))
        return result.finish(Stage::admission);
    auto job = observed(&*result.admission);
    if (!job || job->verified.empty() || (!review && job->verified != job->source_digest))
        return result.finish(Stage::admission);
    if (auto error = result.target.open(root, candidate))
        return result.finish(Stage::candidate, error, 0);
    if (auto error = result.target.lock())
        return result.finish(Stage::candidate, error, 0);
    auto opened = generation::detail::open(result.target.path, true);
    if (auto* error = std::get_if<int>(&opened))
        return result.finish(Stage::candidate, 0, *error);
    {
        auto owned = std::get<sqlite::Database>(transfer::move(opened));
        result.db.reset(owned.release());
    }
    auto guard = fence::detail::guard_state(result.db.get());
    if (auto* error = std::get_if<int>(&guard))
        return result.finish(Stage::candidate, 0, *error);
    if (std::get<std::optional<bool>>(guard) != true)
        return result.finish(Stage::candidate, 0, SQLITE_CONSTRAINT);
    if (auto code = profile(result.db.get(), job->value["profile"]); code != SQLITE_OK)
        return result.finish(Stage::profile, 0, code);
    result.source.emplace(
        data::run(root, static_cast<unsigned>(data::Operation::digest), source, {}, 0, stamp));
    if (!data_ok(&*result.source, false) || result.source->cursor != job->cursor ||
        result.source->digest != job->source_digest)
        return result.finish(Stage::source_proof);
    // We already hold the exclusive candidate lease. Do not reacquire
    // its shared reader lock through data::run.
    result.candidate.emplace();
    auto code = data::detail::digest(result.db.get(), &*result.candidate);
    if (code != SQLITE_OK || result.candidate->crypto ||
        result.candidate->digest != job->verified) {
        result.candidate->stage = data::Stage::digest;
        result.candidate->sqlite = code;
        return result.finish(Stage::candidate_proof, 0, code);
    }
    if (code = swap::detail::verify_revisions(result.db.get(), &rows); code != SQLITE_OK)
        return result.finish(Stage::archive, 0, code);
    auto ready = indexes_ready(result.db.get());
    if (auto* error = std::get_if<int>(&ready))
        return result.finish(Stage::inventory, 0, *error);
    if (code = generation::detail::close(&result.db); code != SQLITE_OK)
        return result.finish(Stage::candidate, 0, code);
    result.seal.emplace(generation::detail::seal_locked(&result.target, true));
    result.seal->generation.assign(candidate);
    if (result.seal->stage != generation::Stage::complete || result.seal->system ||
        result.seal->sqlite || result.seal->cleanup ||
        result.seal->candidate != generation::Extent::committed ||
        result.seal->catalogue != generation::Extent::not_applied)
        return result.finish(Stage::seal);
    result.settlement.emplace(transaction(
        root, true,
        [projection, previous = job->original, id, root, stamp, review = &review,
         ready](sqlite3* catalog, Json rows) -> Result {
            auto projected = projection(catalog, previous);
            if (auto* error = std::get_if<RecoveryFault>(&projected))
                return *error;
            auto original = std::get<Job>(transfer::move(projected));
            auto value = *review ? adopt_reviewed(catalog, transfer::move(original), stamp)
                                 : Result{transfer::move(original)};
            if (auto* error = std::get_if<RecoveryFault>(&value))
                return *error;
            auto exact = std::get<Job>(transfer::move(value));
            wire_json::put(&exact.value, "indexes_ready", std::get<bool>(ready));
            auto declared = exact.value["profile"].dump();
            // The durable owner checks the current frozen marker/guard and exact
            // source cursor again inside the same publication transaction.
            auto code = swap::detail::publish(
                catalog, root, transfer::move(exact), transfer::move(rows),
                transfer::move(declared), stamp, {true, true, true, false, false},
                *review ? std::exchange((*review)->report, {}) : std::string{});
            if (code != SQLITE_OK)
                return fault(swap::Stage::write, code);
            auto loaded = read_job(catalog, id, true);
            if (auto* error = std::get_if<int>(&loaded))
                return fault(swap::Stage::read, *error);
            auto row = std::get<std::optional<Job>>(transfer::move(loaded));
            if (!row || row->phase != State::Committed)
                return fault(swap::Stage::read, SQLITE_CORRUPT);
            return *transfer::move(row);
        },
        transfer::move(rows)));
    if (!ok(&*result.settlement, true))
        return result.finish(Stage::settlement);
    result.job.assign(result.settlement->jobs.front());
    return result.finish(Stage::complete);
}
}
inline Receipt
run(std::string root, std::string id, std::string source, std::string candidate,
    std::string lexical_rows, std::string stamp,
    std::optional<lease::access::shared_access<active_fence::Owner const>> fence_access,
    std::string expected) {
    return detail::publish_verified(transfer::move(root), transfer::move(id),
                                    transfer::move(source), transfer::move(candidate),
                                    transfer::move(lexical_rows), transfer::move(stamp),
                                    transfer::move(fence_access), transfer::move(expected), {});
}
inline Receipt
run(std::string root, std::string id, std::string source, std::string candidate,
    std::string lexical_rows, std::string stamp,
    std::optional<lease::access::shared_access<active_fence::Owner const>> fence_access) {
    return run(transfer::move(root), transfer::move(id), transfer::move(source),
               transfer::move(candidate), transfer::move(lexical_rows), transfer::move(stamp),
               transfer::move(fence_access), {});
}

inline Receipt
publish_reviewed(std::string root, std::string id, std::string source, std::string candidate,
                 std::string lexical_rows, std::string stamp,
                 lease::access::shared_access<active_fence::Owner const> fence_access,
                 ReviewedCandidate approval, std::string expected) {
    return detail::publish_verified(
        transfer::move(root), transfer::move(id), transfer::move(source), transfer::move(candidate),
        transfer::move(lexical_rows), transfer::move(stamp), transfer::move(fence_access),
        transfer::move(expected), transfer::move(approval));
}
inline Receipt
publish_reviewed(std::string root, std::string id, std::string source, std::string candidate,
                 std::string lexical_rows, std::string stamp,
                 lease::access::shared_access<active_fence::Owner const> fence_access,
                 ReviewedCandidate approval) {
    return publish_reviewed(transfer::move(root), transfer::move(id), transfer::move(source),
                            transfer::move(candidate), transfer::move(lexical_rows),
                            transfer::move(stamp), transfer::move(fence_access),
                            transfer::move(approval), {});
}

}
