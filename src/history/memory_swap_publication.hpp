#pragma once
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
    auto stmt = std::get<sqlite::Statement>(std::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return true;
    if (code != SQLITE_ROW)
        return code;
    if ((code = metadata::detail::done(stmt.get())) != SQLITE_OK)
        return code;
    return false;
}
inline bool valid_rows(Json const& rows) {
    if (!rows.is_array())
        return false;
    for (auto const& row : rows)
        if (!row.is_array() || row.size() != 6 || !row[0].is_string() ||
            !row[1].is_number_integer() || !row[2].is_string() || !row[3].is_string() ||
            !row[4].is_string() || !(row[5].is_null() || row[5].is_string()))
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
    Receipt result;
    generation::detail::Candidate target;
    sqlite::Database db;
    auto finish = [&](Stage stage, int system = 0, int code = 0) -> Receipt {
        result.stage = stage;
        result.system = system;
        result.sqlite = code;
        if (auto error = generation::detail::close(db); error && !result.cleanup)
            result.cleanup = error;
        if (auto error = target.close(); error && !result.cleanup)
            result.cleanup = error;
        if (result.cleanup && stage == Stage::complete)
            result.stage = Stage::cleanup;
        return std::move(result);
    };
    if (root.empty() || !text(root) || !identifier(id) || !identifier(source) ||
        !identifier(candidate) || source == candidate || stamp.empty() || !text(stamp))
        return finish(Stage::input);
    auto rows = Json::parse(lexical_rows, nullptr, false);
    if (!valid_rows(rows))
        return finish(Stage::input);
    if (!fence_access || !(*fence_access)->owns(root, source))
        return finish(Stage::fence);
    constexpr auto action = precommit::Action::publish;
    auto projection = [&](sqlite3* catalog, std::string previous) -> Result {
        if (!review)
            return admit(catalog, action, id, source, candidate, std::move(previous));
        auto projected = reviewed_projection(catalog, id, source, candidate,
                                             lease::access::make_ro(std::as_const(*review)));
        if (auto* row = std::get_if<Job>(&projected);
            row && !previous.empty() && row->original != previous)
            return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
        return projected;
    };
    if (review && !valid_review(lease::access::make_ro(std::as_const(*review))))
        return finish(Stage::input);
    result.admission =
        transaction(root, false, [&](sqlite3* catalog) { return projection(catalog, expected); });
    if (!ok(result.admission, false))
        return finish(Stage::admission);
    auto job = observed(result.admission);
    if (!job || job->verified.empty() || (!review && job->verified != job->source_digest))
        return finish(Stage::admission);
    if (auto error = target.open(root, candidate))
        return finish(Stage::candidate, error);
    if (auto error = target.lock())
        return finish(Stage::candidate, error);
    auto opened = generation::detail::open(target.path, true);
    if (auto* error = std::get_if<int>(&opened))
        return finish(Stage::candidate, 0, *error);
    db = std::get<sqlite::Database>(std::move(opened));
    auto guard = fence::detail::guard_state(db.get());
    if (auto* error = std::get_if<int>(&guard))
        return finish(Stage::candidate, 0, *error);
    if (std::get<std::optional<bool>>(guard) != true)
        return finish(Stage::candidate, 0, SQLITE_CONSTRAINT);
    if (auto code = profile(db.get(), job->value["profile"]); code != SQLITE_OK)
        return finish(Stage::profile, 0, code);
    result.source =
        data::run(root, static_cast<unsigned>(data::Operation::digest), source, {}, 0, stamp);
    if (!data_ok(*result.source, false) || result.source->cursor != job->cursor ||
        result.source->digest != job->source_digest)
        return finish(Stage::source_proof);
    // We already hold the exclusive candidate lease. Do not reacquire
    // its shared reader lock through data::run.
    result.candidate.emplace();
    auto code = data::detail::digest(db.get(), *result.candidate);
    if (code != SQLITE_OK || result.candidate->crypto ||
        result.candidate->digest != job->verified) {
        result.candidate->stage = data::Stage::digest;
        result.candidate->sqlite = code;
        return finish(Stage::candidate_proof, 0, code);
    }
    if ((code = swap::detail::verify_revisions(db.get(), rows)) != SQLITE_OK)
        return finish(Stage::archive, 0, code);
    auto ready = indexes_ready(db.get());
    if (auto* error = std::get_if<int>(&ready))
        return finish(Stage::inventory, 0, *error);
    if ((code = generation::detail::close(db)) != SQLITE_OK)
        return finish(Stage::candidate, 0, code);
    result.seal = generation::detail::seal_locked(target, true);
    result.seal->generation = candidate;
    if (result.seal->stage != generation::Stage::complete || result.seal->system ||
        result.seal->sqlite || result.seal->cleanup ||
        result.seal->candidate != generation::Extent::committed ||
        result.seal->catalogue != generation::Extent::not_applied)
        return finish(Stage::seal);
    result.settlement = transaction(root, true, [&](sqlite3* catalog) -> Result {
        auto value = projection(catalog, job->original);
        if (review && std::holds_alternative<Job>(value))
            value = adopt_reviewed(catalog, std::get<Job>(std::move(value)), stamp);
        if (auto* error = std::get_if<RecoveryFault>(&value))
            return *error;
        auto exact = std::get<Job>(std::move(value));
        exact.value["indexes_ready"] = std::get<bool>(ready);
        auto declared = exact.value["profile"].dump();
        // The durable owner checks the current frozen marker/guard and exact
        // source cursor again inside the same publication transaction.
        code = swap::detail::publish(catalog, root, std::move(exact), std::move(rows),
                                     std::move(declared), stamp, {true, true, true, false, false},
                                     review ? std::move(review->report) : std::string{});
        if (code != SQLITE_OK)
            return fault(swap::Stage::write, code);
        auto loaded = read_job(catalog, id, true);
        if (auto* error = std::get_if<int>(&loaded))
            return fault(swap::Stage::read, *error);
        auto row = std::get<std::optional<Job>>(std::move(loaded));
        if (!row || row->phase != State::Committed)
            return fault(swap::Stage::read, SQLITE_CORRUPT);
        return std::move(*row);
    });
    if (!ok(result.settlement, true))
        return finish(Stage::settlement);
    result.job = result.settlement.jobs.front();
    return finish(Stage::complete);
}
}
inline Receipt
run(std::string root, std::string id, std::string source, std::string candidate,
    std::string lexical_rows, std::string stamp,
    std::optional<lease::access::shared_access<active_fence::Owner const>> fence_access = {},
    std::string expected = {}) {
    return detail::publish_verified(std::move(root), std::move(id), std::move(source),
                                    std::move(candidate), std::move(lexical_rows), std::move(stamp),
                                    std::move(fence_access), std::move(expected), {});
}
inline Receipt
publish_reviewed(std::string root, std::string id, std::string source, std::string candidate,
                 std::string lexical_rows, std::string stamp,
                 lease::access::shared_access<active_fence::Owner const> fence_access,
                 ReviewedCandidate approval, std::string expected = {}) {
    return detail::publish_verified(std::move(root), std::move(id), std::move(source),
                                    std::move(candidate), std::move(lexical_rows), std::move(stamp),
                                    std::move(fence_access), std::move(expected),
                                    std::move(approval));
}
}
