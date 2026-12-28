#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "memory_swap_publication.hpp"
#include "memory_swap_facet.hpp"
#include "revision_archive.hpp"
#include "memory_swap_index_runner.hpp"

namespace pal::native_v1::memory::swap_generation {
struct Prepared {
    std::string root, id, source, source_provider, candidate, provider, row;
    swap::Json profile;
    std::unique_ptr<swap_facet::Operation> facet;
};
struct Admitted {
    Prepared work;
};
enum class Stage {
    prepared,
    published,
    launch,
    describe,
    claim,
    snapshot,
    prepare,
    copied,
    replay,
    refresh,
    exact_row,
    fence,
    verify,
    archive,
    lexical,
    publication,
    bind,
    release,
    notice,
    admitted,
    aborted
};
struct Result {
    Stage stage = Stage::launch;
    std::string diagnostic{}, job{};
    std::optional<Prepared> next{};
    std::optional<Admitted> admitted{};
    swap::Receipt storage{};
    std::optional<swap::Receipt> creation{}, failure{};
    std::optional<precommit::Receipt> data{};
    std::optional<swap_facet::Reply> physical{};
    std::optional<active_fence::Receipt> fence{}, release{};
    std::optional<revision_archive::Receipt> archive{};
    std::optional<publication::Receipt> publication{};
};
namespace detail {
using swap::Json;
inline bool physical_ok(swap_facet::Reply const* value, std::string_view provider,
                        std::string_view generation) {
    return value->confirms(provider, generation);
}
inline bool profile_ok(swap_facet::Reply const* value, Prepared const* job,
                       std::string_view generation) {
    return physical_ok(value, job->provider, generation) &&
           Json::parse(value->profile, nullptr, false) == job->profile && value->payload.empty();
}
inline bool data_ok(precommit::Receipt const* value) {
    return value->stage == precommit::Stage::complete && !value->system && !value->sqlite &&
           !value->cleanup && !value->job.empty();
}
inline bool adopt_row(Prepared* job, Result* result, std::string raw, bool new_candidate) {
    auto row = swap::detail::decode_job(raw);
    if (!row || row->id != job->id || row->source != job->source ||
        row->source_provider != job->source_provider || row->target_provider != job->provider ||
        row->value["profile"] != job->profile ||
        (!new_candidate && row->candidate != job->candidate))
        return false;
    job->candidate.assign(std::exchange(row->candidate, {}));
    job->row.assign(result->job.assign(transfer::move(raw)));
    return true;
}
inline bool step(Prepared* job, Result* result, precommit::Action action, std::string stamp) {
    auto capture = action == precommit::Action::capture;
    auto candidate = capture ? std::string{} : job->candidate;
    result->data.emplace(precommit::run(job->root, action, job->id, job->source,
                                        transfer::move(candidate), transfer::move(stamp), {},
                                        job->row));
    if (data_ok(&*result->data))
        return adopt_row(job, result, result->data->job, capture);
    // Preserve the exact durable row even if its subsequent physical
    // effect or cleanup failed. Unknown extents never authorize a write.
    auto const* settled = &result->data->settlement;
    auto const* admitted = &result->data->admission;
    if (settled->extent == swap::Extent::committed && settled->jobs.size() == 1)
        (void)adopt_row(job, result, settled->jobs.front(), capture);
    else if (capture && settled->extent == swap::Extent::not_applied &&
             admitted->extent == swap::Extent::committed && admitted->jobs.size() == 1)
        (void)adopt_row(job, result, admitted->jobs.front(), true);
    return false;
}
inline bool refresh(Prepared* job, Result* result) {
    if (!result->data || !result->data->effect)
        return false;
    auto documents = Json(result->data->effect->documents).dump();
    result->physical.emplace(
        job->facet->invoke({swap_facet::Kind::replay, job->candidate, transfer::move(documents)}));
    return profile_ok(&*result->physical, job, job->candidate);
}
inline swap::Receipt record_failure(Prepared const* job, std::string diagnostic, std::string stamp,
                                    bool published = false) {
    using namespace precommit::detail;
    return transaction(
        job->root, true,
        [job, published, diagnostic = transfer::move(diagnostic),
         stamp = transfer::move(stamp)](sqlite3* db) -> precommit::detail::Result {
            auto loaded = read_job(db, job->id, true);
            if (auto* error = std::get_if<int>(&loaded))
                return fault(swap::Stage::read, *error);
            auto row = std::get<std::optional<Job>>(transfer::move(loaded));
            if (!row || row->original != job->row || row->source != job->source ||
                row->source_provider != job->source_provider || row->candidate != job->candidate ||
                row->target_provider != job->provider || row->value["paused"] == true ||
                !row->dreaming.empty() ||
                (published ? row->phase != State::Committed : !swap::precommit(row->phase)))
                return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
            auto current = head(db);
            if (auto* error = std::get_if<int>(&current))
                return fault(swap::Stage::read, *error);
            if (std::get<std::string>(current) != (published ? job->candidate : job->source))
                return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
            auto binding = metadata::detail::read_binding(db, std::get<std::string>(current));
            if (auto* error = std::get_if<int>(&binding))
                return fault(swap::Stage::read, *error);
            auto actual =
                std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
            if (!actual || actual->provider != (published ? job->provider : job->source_provider) ||
                (published && Json::parse(actual->json, nullptr, false) != job->profile))
                return fault(swap::Stage::guard, SQLITE_MISMATCH);
            auto code = execute(
                db,
                "UPDATE memory_swap_jobs SET state_json=json_set(state_json,'$.error',?1),updated_at=?2 WHERE job_id=?3",
                {diagnostic, stamp, job->id});
            if (code != SQLITE_OK)
                return fault(swap::Stage::write, code);
            wire_json::put(&row->value, "error", diagnostic);
            return readback(db, *transfer::move(row));
        });
}
inline Result fail(Result value, Stage stage, std::string diagnostic) {
    value.stage = stage;
    value.diagnostic.assign(transfer::move(diagnostic));
    return value;
}
inline Result fail_claimed(Prepared job, Result value, Stage stage, std::string diagnostic,
                           std::string stamp) {
    if (!value.data || (value.data->admission.extent != swap::Extent::unknown &&
                        value.data->settlement.extent != swap::Extent::unknown))
        value.failure.emplace(record_failure(&job, diagnostic, stamp));
    if (value.failure && precommit::detail::ok(&*value.failure, true))
        value.job.assign(value.failure->jobs.front());
    return fail(transfer::move(value), stage, transfer::move(diagnostic));
}

}
// Launch and copy while ordinary turns still run. The returned owning
// continuation has no live fence, repository or interpreter borrow.
inline Result admit(std::string root, std::string id, std::unique_ptr<swap_facet::Operation> facet,
                    std::string stamp, bool resume = true,
                    std::optional<swap_facet::Reply> physical = {},
                    std::optional<swap::RecoverySelection> recovery = {},
                    std::string unavailable = {}) {
    using namespace detail;
    using swap_runner::detail::transact;
    using swap_runner::detail::one;
    Json preparation{{"job_id", id}, {"resume", resume}};
    if (recovery) {
        if (resume || !recovery->needs_source || recovery->id != id)
            return fail({}, Stage::launch, "Native prepublication recovery identity invalid");
        wire_json::put(&preparation, "head", recovery->head);
        wire_json::put(&preparation, "job_json", recovery->row);
    }
    Result result{.storage = transact(root, swap::Operation::launch_prepare,
                                      transfer::move(preparation), stamp)};
    auto plan = one(&result.storage);
    if (!plan || (*plan)["action"] != "run" || (*plan)["needs_source"] != true)
        return fail(transfer::move(result), Stage::launch,
                    "Native prepublication launch unavailable");
    auto row = swap::detail::string(&*plan, "job_json"),
         head = swap::detail::string(&*plan, "head");
    auto job = row ? swap::detail::decode_job(*row) : std::optional<swap::detail::Job>{};
    if (!job || !head || job->source != *head || !job->dreaming.empty())
        return fail(transfer::move(result), Stage::launch,
                    "Native prepublication launch identity invalid");

    auto settle_refusal = [root, id, stamp, recovery = transfer::move(recovery)](Result value) {
        if (recovery && value.storage.extent == swap::Extent::not_applied)
            value.failure.emplace(transact(root, swap::Operation::recovery_failure,
                                           {{"job_id", id},
                                            {"head", recovery->head},
                                            {"job_json", recovery->row},
                                            {"error", value.diagnostic}},
                                           stamp));
        return value;
    };
    if (!facet)
        return settle_refusal(fail(transfer::move(result), Stage::launch,
                                   unavailable.empty()
                                       ? "Native prepublication target provider unavailable"
                                       : transfer::move(unavailable)));
    if (!facet->binding().matches(root, job->source_provider, job->source, job->target_provider))
        return settle_refusal(fail(transfer::move(result), Stage::launch,
                                   "Native migration source or target facet identity changed"));
    Prepared work{root,
                  id,
                  job->source,
                  job->source_provider,
                  job->candidate,
                  job->target_provider,
                  *row,
                  job->value["profile"],
                  transfer::move(facet)};
    if (physical)
        result.physical.emplace(*transfer::move(physical));
    else
        result.physical.emplace(work.facet->invoke({swap_facet::Kind::describe, {}, {}}));
    if (!profile_ok(&*result.physical, &work, work.source))
        return settle_refusal(fail(transfer::move(result), Stage::describe,
                                   "Physical target identity differs from the declared migration"));
    Result claimed{.storage = transact(root, swap::Operation::launch_claim,
                                       {{"job_id", id},
                                        {"resume", resume},
                                        {"job_json", *row},
                                        {"head", *head},
                                        {"target_provider", work.provider},
                                        {"profile", work.profile}},
                                       stamp),
                   .physical = transfer::move(result).physical};
    auto claim = one(&claimed.storage);
    if (!claim || (*claim)["action"] != "run" || (*claim)["needs_source"] != true ||
        (*claim)["head"] != work.source)
        return settle_refusal(
            fail(transfer::move(claimed), Stage::claim, "Native prepublication claim refused"));
    auto raw_claim = swap::detail::string(&*claim, "job_json");
    if (!raw_claim)
        return fail(transfer::move(claimed), Stage::claim,
                    "Native prepublication claim row unavailable");
    work.row.assign(claimed.job.assign(*transfer::move(raw_claim)));
    claimed.stage = Stage::admitted;
    claimed.admitted.emplace(Admitted{transfer::move(work)});
    return claimed;
}
inline Result copy(Admitted input, std::string stamp, swap::Receipt storage = {},
                   std::optional<swap::Receipt> creation = {}) {
    using namespace detail;
    auto work = transfer::move(input).work;
    Result result{.storage = transfer::move(storage), .creation = transfer::move(creation)};
    result.job.assign(work.row);
    if (!step(&work, &result, precommit::Action::capture, stamp))
        return fail_claimed(transfer::move(work), transfer::move(result), Stage::snapshot,
                            "Native migration snapshot refused", stamp);
    result.physical.emplace(work.facet->invoke({swap_facet::Kind::prepare, work.candidate, {}}));
    if (!profile_ok(&*result.physical, &work, work.candidate))
        return fail_claimed(transfer::move(work), transfer::move(result), Stage::prepare,
                            "Physical candidate preparation refused", stamp);
    if (!step(&work, &result, precommit::Action::copied, stamp))
        return fail_claimed(transfer::move(work), transfer::move(result), Stage::copied,
                            "Native candidate preparation confirmation refused", stamp);
    if (!step(&work, &result, precommit::Action::replay, stamp))
        return fail_claimed(transfer::move(work), transfer::move(result), Stage::replay,
                            "Native candidate replay refused", stamp);
    if (!refresh(&work, &result))
        return fail_claimed(transfer::move(work), transfer::move(result), Stage::refresh,
                            "Physical replay preparation refused", stamp);
    result.stage = Stage::prepared;
    result.next.emplace(transfer::move(work));
    return result;
}
inline Result prepare(std::string root, std::string id,
                      std::unique_ptr<swap_facet::Operation> facet, std::string stamp,
                      bool resume = true) {
    auto result =
        admit(transfer::move(root), transfer::move(id), transfer::move(facet), stamp, resume);
    if (!result.admitted)
        return result;
    auto admitted = *std::exchange(result.admitted, {});
    auto storage = std::exchange(result.storage, {});
    return copy(transfer::move(admitted), transfer::move(stamp), transfer::move(storage),
                transfer::move(result).creation);
}
// Human start has no caller-generated job or target profile. The
// mounted physical facet describes its own configuration; the native
// durable store reserves the job under the current source binding.
inline Result admit_create(std::string root, std::string source, std::string source_provider,
                           std::string target_provider,
                           std::unique_ptr<swap_facet::Operation> facet, std::string stamp) {
    using namespace detail;
    Result result;
    if (!facet || !swap::detail::identifier(source) || !valid_provider_id(source_provider) ||
        !valid_provider_id(target_provider) ||
        !facet->binding().matches(root, source_provider, source, target_provider))
        return fail(transfer::move(result), Stage::launch,
                    "Native migration source or target declaration unavailable");
    result.physical.emplace(facet->invoke({swap_facet::Kind::describe, {}, {}}));
    auto profile = Json::parse(result.physical->profile, nullptr, false);
    if (!physical_ok(&*result.physical, target_provider, source) ||
        !result.physical->payload.empty() || !swap::detail::valid_profile(&profile) ||
        profile.empty())
        return fail(transfer::move(result), Stage::describe,
                    "Physical target identity unavailable");
    auto identity = precommit::detail::candidate_id();
    if (!identity)
        return fail(transfer::move(result), Stage::launch,
                    "Native migration identity allocation refused");
    identity->replace(0, 4, "swap_");
    Result initialized{
        .storage =
            swap::run(root, static_cast<unsigned>(swap::Operation::initialize), {}, stamp, 0, 0),
        .physical = transfer::move(result).physical};
    if (initialized.storage.stage != swap::Stage::complete || initialized.storage.system ||
        initialized.storage.sqlite || initialized.storage.cleanup)
        return fail(transfer::move(initialized), Stage::launch,
                    "Native migration journal admission refused");
    Json job{{"job_id", *identity},
             {"source_provider", source_provider},
             {"target_provider", target_provider},
             {"source_generation", source},
             {"candidate_generation", ""},
             {"phase", "preparing"},
             {"cursor", 0},
             {"profile", transfer::move(profile)},
             {"verified_digest", ""},
             {"source_digest", ""},
             {"dreaming_run_id", ""},
             {"report", Json::object()},
             {"indexes_ready", false},
             {"error", ""},
             {"paused", false}};
    Result created_job{.storage = swap_runner::detail::transact(root, swap::Operation::create,
                                                                transfer::move(job), stamp),
                       .physical = transfer::move(initialized).physical};
    if (!swap_runner::detail::one(&created_job.storage) ||
        created_job.storage.extent != swap::Extent::committed)
        return fail(transfer::move(created_job), Stage::claim,
                    "Native migration job creation refused");
    // Return the durable identity even if subsequent preparation refuses.
    auto created = created_job.storage.jobs.front();
    auto work = admit(transfer::move(root), *transfer::move(identity), transfer::move(facet),
                      transfer::move(stamp), false, std::exchange(created_job.physical, {}));
    if (work.job.empty())
        work.job.assign(transfer::move(created));
    work.creation.emplace(transfer::move(created_job).storage);
    return work;
}
inline Result create(std::string root, std::string source, std::string source_provider,
                     std::string target_provider, std::unique_ptr<swap_facet::Operation> facet,
                     std::string stamp) {
    auto result =
        admit_create(transfer::move(root), transfer::move(source), transfer::move(source_provider),
                     transfer::move(target_provider), transfer::move(facet), stamp);
    if (!result.admitted)
        return result;
    auto admitted = *std::exchange(result.admitted, {});
    auto storage = std::exchange(result.storage, {});
    return copy(transfer::move(admitted), transfer::move(stamp), transfer::move(storage),
                transfer::move(result).creation);
}
struct Reviewed {
    std::string root, source, candidate;
    publication::ReviewedCandidate approval;
    std::unique_ptr<swap_facet::Operation> facet;
};
namespace detail {
inline Result finalize(Prepared job, Result result, std::string stamp,
                       std::optional<publication::ReviewedCandidate> review) {
    active_fence::Owner fence(1);
    result.fence.emplace(fence.acquire(job.root, job.source));
    if (result.fence->stage != active_fence::Stage::complete || !result.fence->held) {
        if (review)
            return fail(transfer::move(result), Stage::fence,
                        "Native reviewed source writer fence unavailable");
        return fail_claimed(transfer::move(job), transfer::move(result), Stage::fence,
                            "Native source writer fence unavailable", stamp);
    }
    bool reviewed = bool(review);
    auto work = [](Prepared* job, Result* result, std::string stamp,
                   lease::access::shared_access<active_fence::Owner const> fence,
                   std::optional<publication::ReviewedCandidate> review) -> Stage {
        // Replaying an ordinary migration would overwrite the reviewed edits.
        if (!review) {
            if (!step(job, result, precommit::Action::replay, stamp))
                return Stage::replay;
            if (!refresh(job, result))
                return Stage::refresh;
            result->data.emplace(precommit::run(job->root, precommit::Action::verify, job->id,
                                                job->source, job->candidate, stamp, fence,
                                                job->row));
            if (!data_ok(&*result->data))
                return Stage::verify;
            job->row.assign(result->job.assign(result->data->job));
        }
        result->archive.emplace(revision_archive::run(
            job->root, static_cast<unsigned>(revision_archive::Operation::unarchived),
            job->candidate, "null", stamp));
        if (result->archive->stage != revision_archive::Stage::complete ||
            result->archive->system || result->archive->sqlite || result->archive->cleanup ||
            result->archive->extent != revision_archive::Extent::not_applied)
            return Stage::archive;
        result->physical.emplace(job->facet->invoke(
            {swap_facet::Kind::lexical, job->candidate, Json(result->archive->rows).dump()}));
        if (!physical_ok(&*result->physical, job->provider, job->candidate) ||
            !result->physical->profile.empty() || result->physical->payload.empty())
            return Stage::lexical;
        if (review)
            result->publication.emplace(
                publication::publish_reviewed(job->root, job->id, job->source, job->candidate,
                                              std::exchange(result->physical->payload, {}), stamp,
                                              fence, *transfer::move(review), job->row));
        else
            result->publication.emplace(publication::run(
                job->root, job->id, job->source, job->candidate,
                std::exchange(result->physical->payload, {}), stamp, fence, job->row));
        if (result->publication->stage != publication::Stage::complete)
            return Stage::publication;
        result->job.assign(result->publication->job);
        result->physical.emplace(job->facet->invoke({swap_facet::Kind::bind, job->candidate, {}}));
        if (!profile_ok(&*result->physical, job, job->candidate))
            return Stage::bind;
        return Stage::published;
    };
    result.stage = work(&job, &result, stamp, lease::access::make_ro(std::as_const(fence)),
                        transfer::move(review));
    result.release.emplace(fence.release());
    if (result.release->stage != active_fence::Stage::complete && result.stage == Stage::published)
        result.stage = Stage::release;
    if (result.stage != Stage::published) {
        result.diagnostic.assign(
            "Native prepublication finalization refused; inspect exact physical and journal receipts");
        const bool published =
            result.publication && result.publication->settlement.extent == swap::Extent::committed;
        const bool unknown =
            result.publication && result.publication->settlement.extent == swap::Extent::unknown;
        if (published && !result.publication->job.empty())
            job.row.assign(result.publication->job);
        if (!reviewed && !unknown &&
            (!result.data || (result.data->admission.extent != swap::Extent::unknown &&
                              result.data->settlement.extent != swap::Extent::unknown)))
            result.failure.emplace(record_failure(&job, result.diagnostic, stamp, published));
        if (result.failure && precommit::detail::ok(&*result.failure, true))
            result.job.assign(result.failure->jobs.front());
    }
    return result;
}
}
// This continuation may only be given to the storage worker by the
// resident's joined maintenance admission (not a provider callback).
inline Result finish(Prepared job, std::string stamp) {
    using namespace detail;
    auto observed = precommit::detail::transaction(
        job.root, false,
        [id = job.id, source = job.source, candidate = job.candidate, row = job.row](sqlite3* db) {
            return precommit::detail::admit(db, precommit::Action::replay, id, source, candidate,
                                            row);
        });
    Result result{.storage = transfer::move(observed)};
    if (!precommit::detail::ok(&result.storage, false))
        return fail(transfer::move(result), Stage::exact_row,
                    "Native prepared migration row changed");
    return detail::finalize(transfer::move(job), transfer::move(result), transfer::move(stamp), {});
}
inline Result finish_reviewed(Reviewed input, std::string stamp) {
    using namespace detail;

    if (!input.facet || input.root.empty() || !swap::detail::text(input.root) ||
        !publication::detail::valid_review(lease::access::make_ro(std::as_const(input.approval))))
        return fail({}, Stage::launch, "Native review receipt unavailable");
    auto id = precommit::detail::candidate_id();
    if (!id)
        return fail({}, Stage::launch, "Native reviewed identity allocation refused");
    id->replace(0, 4, "swap_");
    Result result{
        .storage = precommit::detail::transaction(
            input.root, false,
            [id = *id, source = input.source, candidate = input.candidate,
             approval = lease::access::make_ro(std::as_const(input.approval))](sqlite3* db) {
                return publication::detail::reviewed_projection(db, id, source, candidate,
                                                                approval);
            })};
    if (!precommit::detail::ok(&result.storage, false))
        return fail(transfer::move(result), Stage::exact_row, "Native reviewed run changed");
    auto row = swap::detail::decode_job(result.storage.jobs.front());
    if (!row || !input.facet->binding().matches(input.root, row->source_provider, input.source,
                                                row->target_provider))
        return fail(transfer::move(result), Stage::launch,
                    "Native reviewed provider binding changed");
    Prepared job{std::exchange(input.root, {}),      *transfer::move(id),
                 std::exchange(input.source, {}),    row->source_provider,
                 std::exchange(input.candidate, {}), row->target_provider,
                 result.storage.jobs.front(),        row->value["profile"],
                 std::exchange(input.facet, {})};
    result.physical.emplace(job.facet->invoke({swap_facet::Kind::describe, {}, {}}));
    if (!profile_ok(&*result.physical, &job, job.source))
        return fail(transfer::move(result), Stage::describe,
                    "Native reviewed provider profile changed");
    return finalize(transfer::move(job), transfer::move(result), transfer::move(stamp),
                    std::exchange(input.approval, {}));
}
}
