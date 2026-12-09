#pragma once
#include "memory_swap_publication.hpp"
#include "memory_swap_facet.hpp"
#include "revision_archive.hpp"
#include "memory_swap_index_runner.hpp"

namespace pal::native_v1::memory::swap_generation {
struct Prepared {
  std::string root, id, source, candidate, provider, row;
  swap::Json profile;
  std::unique_ptr<swap_facet::Operation> facet;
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
  notice
};
struct Result {
  Stage stage = Stage::launch;
  std::string diagnostic, job;
  std::optional<Prepared> next;
  swap::Receipt storage;
  std::optional<swap::Receipt> creation, failure;
  std::optional<precommit::Receipt> data;
  std::optional<swap_facet::Reply> physical;
  std::optional<active_fence::Receipt> fence, release;
  std::optional<revision_archive::Receipt> archive;
  std::optional<publication::Receipt> publication;
};
namespace detail {
using swap::Json;
inline bool physical_ok(swap_facet::Reply const& value, std::string_view provider, std::string_view generation) {
  return value.code == swap_facet::Code::complete && value.provider == provider && value.generation == generation && value.diagnostic.empty();
}
inline bool profile_ok(swap_facet::Reply const& value, Prepared const& job, std::string_view generation) {
  return physical_ok(value, job.provider, generation) && Json::parse(value.profile, nullptr, false) == job.profile && value.payload.empty();
}
inline bool data_ok(precommit::Receipt const& value) {
  return value.stage == precommit::Stage::complete && !value.system && !value.sqlite && !value.cleanup && !value.job.empty();
}
inline bool step(Prepared& job, Result& result, precommit::Action action, std::string stamp) {
  auto candidate = action == precommit::Action::capture ? std::string{} : job.candidate;
  result.data = precommit::run(job.root, action, job.id, job.source, std::move(candidate), std::move(stamp), {}, job.row);
  if(!data_ok(*result.data)) return false;
  auto row = swap::detail::decode_job(result.data->job);
  if(!row || row->id != job.id || row->source != job.source || row->target_provider != job.provider || row->value["profile"] != job.profile ||
     (action != precommit::Action::capture && row->candidate != job.candidate))
    return false;
  job.candidate = std::move(row->candidate);
  job.row = result.job = result.data->job;
  return true;
}
inline bool refresh(Prepared& job, Result& result) {
  if(!result.data || !result.data->effect) return false;
  auto documents = Json(result.data->effect->documents).dump();
  result.physical = job.facet->invoke({swap_facet::Kind::replay, job.candidate, std::move(documents)});
  return profile_ok(*result.physical, job, job.candidate);
}
inline swap::Receipt record_failure(Prepared const& job, std::string diagnostic, std::string stamp, bool published = false) {
  using namespace precommit::detail;
  return transaction(job.root, true, [&](sqlite3* db) -> precommit::detail::Result {
    auto loaded = read_job(db, job.id, true);
    if(auto* error = std::get_if<int>(&loaded)) return fault(swap::Stage::read, *error);
    auto row = std::get<std::optional<Job>>(std::move(loaded));
    if(!row || row->original != job.row || row->source != job.source || row->candidate != job.candidate || row->target_provider != job.provider ||
       row->value["paused"] == true || !row->dreaming.empty() || (published ? row->phase != State::Committed : !swap::precommit(row->phase)))
      return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    auto current = head(db);
    if(auto* error = std::get_if<int>(&current)) return fault(swap::Stage::read, *error);
    if(std::get<std::string>(current) != (published ? job.candidate : job.source)) return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    auto code =
        execute(db, "UPDATE memory_swap_jobs SET state_json=json_set(state_json,'$.error',?1),updated_at=?2 WHERE job_id=?3", {diagnostic, stamp, job.id});
    if(code != SQLITE_OK) return fault(swap::Stage::write, code);
    row->value["error"] = diagnostic;
    return readback(db, std::move(*row));
  });
}
inline Result fail(Result value, Stage stage, std::string diagnostic) {
  value.stage = stage;
  value.diagnostic = std::move(diagnostic);
  return value;
}
}
// Launch and copy while ordinary turns still run. The returned owning
// continuation has no live fence, repository or interpreter borrow.
inline Result prepare(std::string root, std::string id, std::unique_ptr<swap_facet::Operation> facet, std::string stamp, bool resume = true) {
  using namespace detail;
  using swap_runner::detail::transact;
  using swap_runner::detail::one;
  Result result;
  result.storage = transact(root, swap::Operation::launch_prepare, {{"job_id", id}, {"resume", resume}}, stamp);
  auto plan = one(result.storage);
  if(!plan || !facet || (*plan)["action"] != "run" || (*plan)["needs_source"] != true)
    return fail(std::move(result), Stage::launch, "Native prepublication launch unavailable");
  auto row = swap::detail::string(*plan, "job_json"), head = swap::detail::string(*plan, "head");
  auto job = row ? swap::detail::decode_job(*row) : std::optional<swap::detail::Job>{};
  if(!job || !head || job->source != *head || !job->dreaming.empty())
    return fail(std::move(result), Stage::launch, "Native prepublication launch identity invalid");
  Prepared work{root, id, job->source, job->candidate, job->target_provider, *row, job->value["profile"], std::move(facet)};
  result.physical = work.facet->invoke({swap_facet::Kind::describe, {}, {}});
  if(!profile_ok(*result.physical, work, work.source))
    return fail(std::move(result), Stage::describe, "Physical target identity differs from the declared migration");
  result.storage =
      transact(root, swap::Operation::launch_claim,
               {{"job_id", id}, {"resume", resume}, {"job_json", *row}, {"head", *head}, {"target_provider", work.provider}, {"profile", work.profile}}, stamp);
  auto claim = one(result.storage);
  if(!claim || (*claim)["action"] != "run" || (*claim)["needs_source"] != true || (*claim)["head"] != *head)
    return fail(std::move(result), Stage::claim, "Native prepublication claim refused");
  auto raw_claim = swap::detail::string(*claim, "job_json");
  if(!raw_claim) return fail(std::move(result), Stage::claim, "Native prepublication claim row unavailable");
  work.row = std::move(*raw_claim);
  if(!step(work, result, precommit::Action::capture, stamp)) return fail(std::move(result), Stage::snapshot, "Native migration snapshot refused");
  result.physical = work.facet->invoke({swap_facet::Kind::prepare, work.candidate, {}});
  if(!profile_ok(*result.physical, work, work.candidate)) return fail(std::move(result), Stage::prepare, "Physical candidate preparation refused");
  if(!step(work, result, precommit::Action::copied, stamp)) return fail(std::move(result), Stage::copied, "Native candidate preparation confirmation refused");
  if(!step(work, result, precommit::Action::replay, stamp)) return fail(std::move(result), Stage::replay, "Native candidate replay refused");
  if(!refresh(work, result)) return fail(std::move(result), Stage::refresh, "Physical replay preparation refused");
  result.stage = Stage::prepared;
  result.next.emplace(std::move(work));
  return result;
}
// Human start has no caller-generated job or target profile. The
// mounted physical facet describes its own configuration; the native
// durable store reserves the job under the current source binding.
inline Result create(std::string root, std::string source, std::string source_provider, std::string target_provider,
                     std::unique_ptr<swap_facet::Operation> facet, std::string stamp) {
  using namespace detail;
  Result result;
  if(!facet || !swap::detail::identifier(source) || source_provider.empty() || target_provider.empty() || !swap::detail::text(source_provider) ||
     !swap::detail::text(target_provider))
    return fail(std::move(result), Stage::launch, "Native migration source or target declaration unavailable");
  result.physical = facet->invoke({swap_facet::Kind::describe, {}, {}});
  auto profile = Json::parse(result.physical->profile, nullptr, false);
  if(!physical_ok(*result.physical, target_provider, source) || !result.physical->payload.empty() || !swap::detail::valid_profile(profile) || profile.empty())
    return fail(std::move(result), Stage::describe, "Physical target identity unavailable");
  auto identity = precommit::detail::candidate_id();
  if(!identity) return fail(std::move(result), Stage::launch, "Native migration identity allocation refused");
  identity->replace(0, 4, "swap_");
  result.storage = swap::run(root, static_cast<unsigned>(swap::Operation::initialize), {}, stamp, 0, 0);
  if(result.storage.stage != swap::Stage::complete || result.storage.system || result.storage.sqlite || result.storage.cleanup)
    return fail(std::move(result), Stage::launch, "Native migration journal admission refused");
  Json job{{"job_id", *identity},
           {"source_provider", source_provider},
           {"target_provider", target_provider},
           {"source_generation", source},
           {"candidate_generation", ""},
           {"phase", "preparing"},
           {"cursor", 0},
           {"profile", std::move(profile)},
           {"verified_digest", ""},
           {"source_digest", ""},
           {"dreaming_run_id", ""},
           {"report", Json::object()},
           {"indexes_ready", false},
           {"error", ""},
           {"paused", false}};
  result.storage = swap_runner::detail::transact(root, swap::Operation::create, std::move(job), stamp);
  if(!swap_runner::detail::one(result.storage) || result.storage.extent != swap::Extent::committed)
    return fail(std::move(result), Stage::claim, "Native migration job creation refused");
  // Return the durable identity even if subsequent preparation refuses.
  auto created = result.storage.jobs.front();
  auto work = prepare(std::move(root), std::move(*identity), std::move(facet), std::move(stamp), false);
  if(work.job.empty()) work.job = std::move(created);
  work.creation = std::move(result.storage);
  return work;
}
// This continuation may only be given to the storage worker by the
// resident's joined maintenance admission (not a provider callback).
inline Result finish(Prepared job, std::string stamp) {
  using namespace detail;
  Result result;
  auto observed = precommit::detail::transaction(
      job.root, false, [&](sqlite3* db) { return precommit::detail::admit(db, precommit::Action::replay, job.id, job.source, job.candidate, job.row); });
  result.storage = std::move(observed);
  if(!precommit::detail::ok(result.storage, false)) return fail(std::move(result), Stage::exact_row, "Native prepared migration row changed");
  active_fence::Owner fence(1);
  result.fence = fence.acquire(job.root, job.source);
  if(result.fence->stage != active_fence::Stage::complete || !result.fence->held)
    return fail(std::move(result), Stage::fence, "Native source writer fence unavailable");
  auto work = [&]() -> Stage {
    if(!step(job, result, precommit::Action::replay, stamp)) return Stage::replay;
    if(!refresh(job, result)) return Stage::refresh;
    result.data =
        precommit::run(job.root, precommit::Action::verify, job.id, job.source, job.candidate, stamp, lease::access::make_ro(std::as_const(fence)), job.row);
    if(!data_ok(*result.data)) return Stage::verify;
    job.row = result.job = result.data->job;
    result.archive = revision_archive::run(job.root, static_cast<unsigned>(revision_archive::Operation::unarchived), job.candidate, "null", stamp);
    if(result.archive->stage != revision_archive::Stage::complete || result.archive->system || result.archive->sqlite || result.archive->cleanup ||
       result.archive->extent != revision_archive::Extent::not_applied)
      return Stage::archive;
    result.physical = job.facet->invoke({swap_facet::Kind::lexical, job.candidate, Json(result.archive->rows).dump()});
    if(!physical_ok(*result.physical, job.provider, job.candidate) || !result.physical->profile.empty() || result.physical->payload.empty())
      return Stage::lexical;
    result.publication = publication::run(job.root, job.id, job.source, job.candidate, std::move(result.physical->payload), stamp,
                                          lease::access::make_ro(std::as_const(fence)), job.row);
    if(result.publication->stage != publication::Stage::complete) return Stage::publication;
    result.job = result.publication->job;
    result.physical = job.facet->invoke({swap_facet::Kind::bind, job.candidate, {}});
    if(!profile_ok(*result.physical, job, job.candidate)) return Stage::bind;
    return Stage::published;
  };
  result.stage = work();
  result.release = fence.release();
  if(result.release->stage != active_fence::Stage::complete && result.stage == Stage::published) result.stage = Stage::release;
  if(result.stage != Stage::published) {
    result.diagnostic = "Native prepublication finalization refused; inspect exact physical and journal receipts";
    const bool published = result.publication && result.publication->settlement.extent == swap::Extent::committed;
    const bool unknown = result.publication && result.publication->settlement.extent == swap::Extent::unknown;
    if(published && !result.publication->job.empty()) job.row = result.publication->job;
    if(!unknown) result.failure = record_failure(job, result.diagnostic, stamp, published);
  }
  return result;
}
}
