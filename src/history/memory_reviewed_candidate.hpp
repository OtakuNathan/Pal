#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "memory_swap_precommit.hpp"

namespace pal::native_v1::memory::publication {
// Submitted by the reviewer after semantic verification. Neither the
// provider nor the target embedding profile can be selected here.
struct ReviewedCandidate {
    std::string run, report, source_digest, candidate_digest;
    std::uint64_t source_cursor;
};
namespace detail {
using namespace precommit::detail;

// Construct an unpublished projection. No migration job exists until
// both physical proofs have succeeded. Re-read inside the commit transaction.
inline Result reviewed_projection(sqlite3* db, std::string id, std::string source,
                                  std::string candidate,
                                  lease::access::shared_access<ReviewedCandidate const> approval) {
    if (!identifier(id) || !identifier(source) || !identifier(candidate) || candidate == source ||
        !identifier(approval->run))
        return fault(swap::Stage::input, SQLITE_MISUSE);
    auto observed = head(db);
    if (auto* error = std::get_if<int>(&observed))
        return fault(swap::Stage::read, *error);
    if (std::get<std::string>(observed) != source)
        return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    if (auto code = data::detail::registered(db, candidate, true); code != SQLITE_OK)
        return fault(swap::Stage::candidate, code);
    auto binding = metadata::detail::read_binding(db, source);
    if (auto* error = std::get_if<int>(&binding))
        return fault(swap::Stage::read, *error);
    auto selected = std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
    if (!selected || !valid_provider_id(selected->provider))
        return fault(swap::Stage::guard, SQLITE_MISMATCH);
    auto identity = metadata::detail::parse_profile(db, selected->json);
    if (auto* error = std::get_if<int>(&identity))
        return fault(swap::Stage::read, *error);
    if (std::get<metadata::Profile>(identity).empty())
        return fault(swap::Stage::guard, SQLITE_MISMATCH);
    auto profile = Json::parse(selected->json, nullptr, false);
    if (!swap::detail::valid_profile(&profile))
        return fault(swap::Stage::read, SQLITE_CORRUPT);
    // Refuse an existing owner before sealing its candidate. Repeat under
    // the catalogue writer transaction to close the admission race.
    bool journal = false;
    if (auto code = exists(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1",
                           "memory_swap_jobs", &journal);
        code != SQLITE_OK)
        return fault(swap::Stage::read, code);
    if (journal) {
        bool taken = false;
        auto code = exists(
            db,
            "SELECT 1 FROM memory_swap_jobs WHERE job_id=json_extract(?1,'$[0]') OR candidate_generation=json_extract(?1,'$[1]') "
            "OR json_extract(state_json,'$.dreaming_run_id')=json_extract(?1,'$[2]') LIMIT 1",
            Json::array({id, candidate, approval->run}).dump(), &taken);
        if (code != SQLITE_OK)
            return fault(swap::Stage::read, code);
        if (taken)
            return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    }
    Json job{{"job_id", id},
             {"source_provider", selected->provider},
             {"target_provider", selected->provider},
             {"source_generation", source},
             {"candidate_generation", candidate},
             {"phase", swap::spelling(State::Preparing)},
             {"cursor", approval->source_cursor},
             {"profile", transfer::move(profile)},
             {"verified_digest", approval->candidate_digest},
             {"source_digest", approval->source_digest},
             {"dreaming_run_id", approval->run},
             {"indexes_ready", false},
             {"error", ""},
             {"paused", false}};
    // Keep the report opaque, including numbers wider than a JSON DOM integer.
    auto prepared = metadata::detail::statement(
        db,
        "SELECT json_set(?1,'$.report',json(report_json)) FROM dreaming_runs WHERE run_id=?2 AND source_generation=?3 "
        "AND status='publishing' AND report_json=?4 AND json_extract(report_json,'$.generation_id')=?5 "
        "AND json_extract(report_json,'$.outcome')='merged'",
        job.dump());
    if (auto* error = std::get_if<int>(&prepared))
        return fault(swap::Stage::read, *error);
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    int index = 2;
    for (std::string_view value : std::initializer_list<std::string_view>{
             approval->run, source, approval->report, candidate})
        if (auto code = sqlite::bind_text(stmt.get(), index++, value); code != SQLITE_OK)
            return fault(swap::Stage::read, code);
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    if (code != SQLITE_ROW)
        return fault(swap::Stage::read, code);
    auto row = sqlite::column_text(stmt.get(), 0);
    if (!row.valid || !row.value)
        return fault(swap::Stage::read, SQLITE_CORRUPT);
    if (code = metadata::detail::done(stmt.get()); code != SQLITE_OK)
        return fault(swap::Stage::read, code);
    auto decoded = swap::detail::decode_job(*row.value);
    if (!decoded)
        return fault(swap::Stage::read, SQLITE_CORRUPT);
    decoded->original.assign(std::exchange(*row.value, {}));
    if (code = canonical_job(db, &*decoded); code != SQLITE_OK)
        return fault(swap::Stage::read, code);
    return *transfer::move(decoded);
}

inline Result adopt_reviewed(sqlite3* db, Job job, std::string stamp) {
    for (auto event : {Event::Snapshot, Event::Copied, Event::Verified}) {
        auto next = swap::transition(job.phase, event, {true, true, true, false, false});
        if (!next)
            return fault(swap::Stage::guard, SQLITE_CONSTRAINT);
        job.phase = *next;
    }
    if (auto code = exec(db, swap::detail::schema); code != SQLITE_OK)
        return fault(swap::Stage::schema, code);
    auto code = execute(
        db,
        "INSERT INTO memory_swap_jobs SELECT ?1,?2,?3,?4,json_set(?5,'$.phase',?2),?6 "
        "WHERE NOT EXISTS(SELECT 1 FROM memory_swap_jobs WHERE candidate_generation=?4 OR json_extract(state_json,'$.dreaming_run_id')=?7)",
        {job.id, swap::spelling(job.phase), job.source, job.candidate, job.original, stamp,
         job.dreaming});
    if (code != SQLITE_OK)
        return fault(swap::Stage::write, code);
    wire_json::put(&job.value, "phase", swap::spelling(job.phase));
    return readback(db, transfer::move(job));
}
}
}
