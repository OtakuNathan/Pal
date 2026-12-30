#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "l3_provider_id.hpp"
#include "memory_swap_policy.hpp"
#include "dreaming_attempt.hpp"
#include "catalogue_metadata.hpp"
#include "generation_import.hpp"
#include <nlohmann/json.hpp>

namespace pal::native_v1::memory::swap {
enum class Operation : unsigned {
    initialize,
    create,
    save,
    load,
    pending,
    reserve,
    advance,
    publish,
    pause,
    launch_prepare,
    launch_claim,
    index_step,
    failure_record,
    recovery_prepare,
    recovery_failure
};
enum class Stage {
    complete,
    input,
    open,
    begin,
    schema,
    read,
    stale,
    guard,
    candidate,
    write,
    archive,
    commit,
    cleanup
};
enum class Extent { not_applied, committed, unknown };
// Detached cold observation, never a reservation. The subsequent
// automatic claim must re-observe this exact job and committed head.
struct RecoverySelection {
    std::string id, head, row;
    bool needs_source = false;
};
struct RecoveryScope {
    std::string provider;
    bool notice_free = false;
    std::optional<std::string> generation{};
    bool allow_prepublication = true;
    bool allow_index = true;
    std::optional<std::vector<std::string>> generation_targets{};
};
enum class RecoveryReason {
    prepublication,
    foreign_owner,
    target_binding,
    notice_required,
    index_unmounted
};
struct RecoveryDeferral {
    std::string id;
    RecoveryReason reason;
};
struct RecoveryPlan {
    std::optional<RecoverySelection> selected;
    std::vector<std::string> superseded;
    std::vector<RecoveryDeferral> deferred;
};
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent extent = Extent::not_applied;
    std::vector<std::string> jobs;
    std::optional<RecoveryPlan> recovery{};
};
using Json = nlohmann::json;
using Profile = metadata::Profile;
namespace detail {
using catalogue::detail::exec;
using metadata::detail::statement;
using metadata::detail::done;
using metadata::detail::text;
using catalogue::detail::identifier;
constexpr char schema[] =
    "CREATE TABLE IF NOT EXISTS memory_swap_jobs (job_id TEXT PRIMARY KEY, phase TEXT NOT NULL, source_generation TEXT NOT NULL, "
    "candidate_generation TEXT NOT NULL, state_json TEXT NOT NULL, updated_at TEXT NOT NULL)";
struct Job {
    std::string id, source_provider, target_provider, source, candidate, verified, source_digest,
        dreaming;
    std::uint64_t cursor;
    State phase;
    Json value;
    std::string original{}; // retained only for detached status presentation
};
inline std::optional<std::string> string(Json const* obj, char const* key) {
    auto i = obj->find(key);
    if (i == obj->end() || !i->is_string())
        return {};
    return i->get<std::string>();
}
inline bool valid_profile(Json const* value) {
    if (!value->is_object())
        return false;
    for (auto item = (*value).cbegin(); item != (*value).cend(); ++item)
        if (!item->is_string() && !item->is_null())
            return false;
    return true;
}
inline std::optional<Job> decode(Json value) {
    if (!value.is_object() || value.size() != 15)
        return {};
    auto id = string(&value, "job_id"), source_provider = string(&value, "source_provider"),
         target_provider = string(&value, "target_provider"),
         source = string(&value, "source_generation"),
         candidate = string(&value, "candidate_generation"), phase = string(&value, "phase"),
         verified = string(&value, "verified_digest"),
         source_digest = string(&value, "source_digest"),
         dreaming = string(&value, "dreaming_run_id"), error = string(&value, "error");
    if (!id || !identifier(*id) || !source_provider || source_provider->empty() ||
        !text(*source_provider) || !target_provider || target_provider->empty() ||
        !text(*target_provider) || !source || !identifier(*source) || !candidate ||
        (!candidate->empty() && (!identifier(*candidate) || *candidate == *source)) || !phase ||
        !verified || !source_digest || !dreaming || !error || !value.contains("cursor") ||
        !value["cursor"].is_number_unsigned() || !value.contains("profile") ||
        !valid_profile(&value["profile"]) || !value.contains("report") ||
        !value["report"].is_object() || !value.contains("indexes_ready") ||
        !value["indexes_ready"].is_boolean() || !value.contains("paused") ||
        !value["paused"].is_boolean())
        return {};
    auto parsed = state(*phase);
    if (!parsed)
        return {};
    return Job{*transfer::move(id),
               *transfer::move(source_provider),
               *transfer::move(target_provider),
               *transfer::move(source),
               *transfer::move(candidate),
               *transfer::move(verified),
               *transfer::move(source_digest),
               *transfer::move(dreaming),
               value["cursor"].get<std::uint64_t>(),
               *parsed,
               transfer::move(value)};
}
inline std::optional<Job> decode_job(std::string value) {
    return decode(Json::parse(value, nullptr, false));
}
inline bool stable(Job const* old, Job const* next) {
    return old->id == next->id && old->source_provider == next->source_provider &&
           old->target_provider == next->target_provider && old->source == next->source &&
           old->value["profile"] == next->value["profile"];
}
inline std::variant<std::optional<Job>, int> read_job(sqlite3* db, std::string id,
                                                      bool retain_original) {
    auto prepared = statement(
        db,
        "SELECT phase,source_generation,candidate_generation,state_json FROM memory_swap_jobs WHERE job_id=?1",
        id);
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE)
        return std::optional<Job>{};
    if (code != SQLITE_ROW)
        return code;
    auto phase = sqlite::column_text(stmt.get(), 0), source = sqlite::column_text(stmt.get(), 1),
         candidate = sqlite::column_text(stmt.get(), 2), json = sqlite::column_text(stmt.get(), 3);
    if (!phase.valid || !phase.value || !source.valid || !source.value || !candidate.valid ||
        !candidate.value || !json.valid || !json.value)
        return SQLITE_CORRUPT;
    auto job =
        retain_original ? decode_job(*json.value) : decode_job(std::exchange(*json.value, {}));
    if (!job || job->id != id || spelling(job->phase) != *phase.value ||
        job->source != *source.value || job->candidate != *candidate.value)
        return SQLITE_CORRUPT;
    if (code = done(stmt.get()); code != SQLITE_OK)
        return code;
    if (retain_original)
        job->original.assign(std::exchange(*json.value, {}));
    return job;
}
inline std::variant<std::optional<Job>, int> read_job(sqlite3* db, std::string id) {
    return read_job(db, transfer::move(id), false);
}

inline std::variant<std::string, int> head(sqlite3* db) {
    auto result = catalogue::detail::observed_head(db);
    if (auto* error = std::get_if<int>(&result))
        return *error;
    auto value = std::get<std::optional<std::string>>(transfer::move(result));
    return value ? std::variant<std::string, int>(*transfer::move(value))
                 : std::variant<std::string, int>(SQLITE_NOTFOUND);
}
inline int execute(sqlite3* db, char const* sql, std::initializer_list<std::string_view> values,
                   bool zero_ok, bool fts) {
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
    if (auto code = done(stmt.get()); code != SQLITE_OK)
        return code;
    auto changed = sqlite3_changes(db);
    if (changed != 1 && !(zero_ok && changed == 0))
        return SQLITE_CONSTRAINT;
    if (!fts && sqlite3_total_changes(db) - before != changed)
        return SQLITE_CORRUPT;
    return SQLITE_OK;
}
inline int execute(sqlite3* db, char const* sql, std::initializer_list<std::string_view> values) {
    return execute(db, sql, transfer::move(values), false, false);
}

inline int write_job(sqlite3* db, Job job, std::string stamp, bool create) {
    auto json = job.value.dump();
    auto code = execute(
        db,
        create
            ? "INSERT INTO memory_swap_jobs VALUES(?1,?2,?3,?4,?5,?6)"
            : "UPDATE memory_swap_jobs SET phase=?2,source_generation=?3,candidate_generation=?4,state_json=?5,updated_at=?6 WHERE job_id=?1",
        {job.id, spelling(job.phase), job.source, job.candidate, json, stamp});
    if (code != SQLITE_OK)
        return code;
    auto observed = read_job(db, job.id);
    if (auto* error = std::get_if<int>(&observed))
        return *error;
    auto row = std::get<std::optional<Job>>(transfer::move(observed));
    return row && row->value == job.value ? SQLITE_OK : SQLITE_CORRUPT;
}
inline int exists(sqlite3* db, char const* sql, std::string value, bool* out) {
    auto prepared = statement(db, sql, transfer::move(value));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code == SQLITE_DONE) {
        *out = false;
        return SQLITE_OK;
    }
    if (code != SQLITE_ROW)
        return code;
    *out = true;
    return done(stmt.get());
}
// Called only after the caller has joined the exact resident worker (or
// established that the independent composition has none). A Dreaming
// job belongs to a different owner and cannot be paused by this port.
struct PausedJob {
    Job job;
    bool changed;
};
inline std::variant<PausedJob, int> pause_loaded(sqlite3* db, Job old, std::string stamp) {
    auto id = old.id;
    bool duplicate = false;
    if (auto code = exists(
            db,
            "SELECT 1 FROM json_tree(?1) WHERE key IS NOT NULL GROUP BY parent,key HAVING count(*)>1 LIMIT 1",
            old.original, &duplicate);
        code != SQLITE_OK)
        return code;
    if (duplicate)
        return SQLITE_CORRUPT;
    if (old.phase == State::Complete || old.phase == State::Superseded)
        return PausedJob{transfer::move(old), false};
    if (!old.dreaming.empty())
        return SQLITE_AUTH;
    constexpr std::string_view notice = "Migration paused; resume this job to continue";
    // Change exactly two owned fields, retaining opaque JSON lexemes and
    // every other row field. No reconstruction of the job or phase.
    auto code = execute(
        db,
        "UPDATE memory_swap_jobs SET state_json=json_set(state_json,'$.paused',json('true'),'$.error',?1),updated_at=?2 WHERE job_id=?3",
        {notice, stamp, id});
    if (code != SQLITE_OK)
        return code;
    wire_json::put(&old.value, "paused", true);
    wire_json::put(&old.value, "error", notice);
    auto observed = read_job(db, id, true);
    if (auto* error = std::get_if<int>(&observed))
        return *error;
    auto row = std::get<std::optional<Job>>(transfer::move(observed));
    if (!row || row->value != old.value)
        return SQLITE_CORRUPT;
    return PausedJob{*transfer::move(row), true};
}
inline std::variant<PausedJob, int> pause_job(sqlite3* db, std::string id, std::string stamp) {
    auto loaded = read_job(db, transfer::move(id), true);
    if (auto* error = std::get_if<int>(&loaded))
        return *error;
    auto old = std::get<std::optional<Job>>(transfer::move(loaded));
    if (!old)
        return SQLITE_NOTFOUND;
    return pause_loaded(db, *transfer::move(old), transfer::move(stamp));
}
// One durable observation and exact claim for the enclosing worker owner.
// The opaque row token is not a capability to launch a different job.
struct LaunchPlan {
    Job job;
    std::string generation;
    Launch action;
    bool needs_source, changed;
};
inline int canonical_job(sqlite3* db, Job const* job) {
    bool duplicate = false;
    auto code = exists(
        db,
        "SELECT 1 FROM json_tree(?1) WHERE key IS NOT NULL GROUP BY parent,key HAVING count(*)>1 LIMIT 1",
        job->original, &duplicate);
    return code != SQLITE_OK ? code : duplicate ? SQLITE_CORRUPT : SQLITE_OK;
}
inline std::variant<Job, int> update_launch(sqlite3* db, Job job, State phase, std::string stamp) {
    // Only the generated phase and owned pause/error fields can change.
    auto code = execute(
        db,
        "UPDATE memory_swap_jobs SET phase=?1,state_json=json_set(state_json,'$.phase',?1,'$.paused',json('false'),'$.error',''),updated_at=?2 WHERE job_id=?3",
        {spelling(phase), stamp, job.id});
    if (code != SQLITE_OK)
        return code;
    wire_json::put(&job.value, "phase", spelling(phase));
    wire_json::put(&job.value, "paused", false);
    wire_json::put(&job.value, "error", "");
    auto observed = read_job(db, job.id, true);
    if (auto* error = std::get_if<int>(&observed))
        return *error;
    auto row = std::get<std::optional<Job>>(transfer::move(observed));
    if (!row || row->value != job.value || row->phase != phase)
        return SQLITE_CORRUPT;
    return *transfer::move(row);
}
inline std::variant<LaunchPlan, int> prepare_launch(sqlite3* db, std::string id, bool resume,
                                                    std::string stamp,
                                                    std::optional<RecoverySelection> selection) {
    auto row = read_job(db, transfer::move(id), true);
    if (auto* error = std::get_if<int>(&row))
        return *error;
    auto job = std::get<std::optional<Job>>(transfer::move(row));
    if (!job)
        return SQLITE_NOTFOUND;
    if (auto code = canonical_job(db, &*job); code != SQLITE_OK)
        return code;
    auto current = head(db);
    if (auto* error = std::get_if<int>(&current))
        return *error;
    auto generation = std::get<std::string>(transfer::move(current));
    if (selection && (resume || selection->id != job->id || selection->head != generation ||
                      selection->row != job->original))
        return SQLITE_CONSTRAINT;
    Facts facts{generation == job->source, false, false, generation == job->candidate};
    auto action = launch(job->phase, facts, job->value["paused"].get<bool>() && !resume);
    bool needs_source = precommit(job->phase) && !facts.published;
    if (action != Launch::ignore && needs_source && !job->dreaming.empty())
        return SQLITE_AUTH;
    bool changed = action == Launch::supersede;
    if (changed) {
        auto phase = transition(job->phase, Event::Supersede, facts);
        if (!phase)
            return SQLITE_CONSTRAINT;
        auto next = update_launch(db, *std::exchange(job, {}), *phase, transfer::move(stamp));
        if (auto* error = std::get_if<int>(&next))
            return *error;
        job.emplace(std::get<Job>(transfer::move(next)));
    }
    return LaunchPlan{*transfer::move(job), transfer::move(generation), action,
                      action == Launch::run && needs_source, changed};
}
inline std::variant<LaunchPlan, int> claim_launch(sqlite3* db, std::string id, bool resume,
                                                  std::string expected_head,
                                                  std::string expected_job,
                                                  std::string target_provider, Json profile,
                                                  std::string stamp) {
    auto row = read_job(db, transfer::move(id), true);
    if (auto* error = std::get_if<int>(&row))
        return *error;
    auto job = std::get<std::optional<Job>>(transfer::move(row));
    if (!job || job->original != expected_job)
        return SQLITE_CONSTRAINT;
    if (auto code = canonical_job(db, &*job); code != SQLITE_OK)
        return code;
    auto current = head(db);
    if (auto* error = std::get_if<int>(&current))
        return *error;
    auto generation = std::get<std::string>(transfer::move(current));
    if (generation != expected_head)
        return SQLITE_CONSTRAINT;
    Facts facts{generation == job->source, false, false, generation == job->candidate};
    auto paused = job->value["paused"].get<bool>();
    if (launch(job->phase, facts, paused && !resume) != Launch::run)
        return SQLITE_CONSTRAINT;
    bool needs_source = precommit(job->phase) && !facts.published;
    if (needs_source && !job->dreaming.empty())
        return SQLITE_AUTH;
    if (target_provider != job->target_provider || profile != job->value["profile"])
        return SQLITE_MISMATCH;
    if (facts.published || needs_source) {
        auto binding = metadata::detail::read_binding(db, generation);
        if (auto* error = std::get_if<int>(&binding))
            return *error;
        auto observed = std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
        if (!observed ||
            observed->provider != (facts.published ? target_provider : job->source_provider) ||
            (facts.published && Json::parse(observed->json, nullptr, false) != profile))
            return SQLITE_MISMATCH;
    }
    const bool changed =
        paused || (needs_source && !job->value["error"].get_ptr<const std::string*>()->empty());
    if (changed) {
        auto phase = job->phase;
        auto next = update_launch(db, *std::exchange(job, {}), phase, transfer::move(stamp));
        if (auto* error = std::get_if<int>(&next))
            return *error;
        job.emplace(std::get<Job>(transfer::move(next)));
    }
    return LaunchPlan{*transfer::move(job), transfer::move(generation), Launch::run, needs_source,
                      changed};
}
inline std::string launch_receipt(LaunchPlan value) {
    std::string_view action = value.action == Launch::run         ? "run"
                              : value.action == Launch::supersede ? "supersede"
                                                                  : "ignore";
    return Json{{"action", action},
                {"job_json", std::exchange(value.job.original, {})},
                {"head", std::exchange(value.generation, {})},
                {"needs_source", value.needs_source}}
        .dump();
}
// The worker contributes a scoped physical batch receipt; the catalogue
// owns continuation, terminal publication and stale-generation reduction.
enum class IndexAction { stop, batch, finish, failure };
struct IndexStep {
    Job job;
    IndexAction action;
    std::string error;
    bool changed;
};
inline std::variant<Job, int> update_index(sqlite3* db, Job job, State phase, bool indexed,
                                           std::string stamp) {
    auto code = execute(
        db,
        "UPDATE memory_swap_jobs SET phase=?1,state_json=json_set(state_json,'$.phase',?1,'$.indexes_ready',json(?2),'$.error',''),updated_at=?3 WHERE job_id=?4",
        {spelling(phase), indexed ? "true" : "false", stamp, job.id});
    if (code != SQLITE_OK)
        return code;
    wire_json::put(&job.value, "phase", spelling(phase));
    wire_json::put(&job.value, "indexes_ready", indexed);
    wire_json::put(&job.value, "error", "");
    auto observed = read_job(db, job.id, true);
    if (auto* error = std::get_if<int>(&observed))
        return *error;
    auto row = std::get<std::optional<Job>>(transfer::move(observed));
    if (!row || row->value != job.value || row->phase != phase)
        return SQLITE_CORRUPT;
    return *transfer::move(row);
}
inline std::variant<IndexStep, int> index_step(sqlite3* db, std::string id, std::string expected,
                                               Json report, std::string stamp) {
    auto loaded = read_job(db, transfer::move(id), true);
    if (auto* error = std::get_if<int>(&loaded))
        return *error;
    auto job = std::get<std::optional<Job>>(transfer::move(loaded));
    if (!job)
        return SQLITE_NOTFOUND;
    if (auto code = canonical_job(db, &*job); code != SQLITE_OK)
        return code;
    if (!expected.empty() && job->original != expected)
        return SQLITE_CONSTRAINT;
    if (job->phase == State::Complete || job->phase == State::Superseded)
        return IndexStep{*transfer::move(job), IndexAction::stop, {}, false};
    if (job->value["paused"].get<bool>())
        return SQLITE_AUTH;
    auto head_result = head(db);
    if (auto* error = std::get_if<int>(&head_result))
        return *error;
    auto generation = std::get<std::string>(transfer::move(head_result));
    Facts facts{generation == job->source, false, false, generation == job->candidate};
    auto change = [db](Job job, Facts facts, std::string stamp, Event event, IndexAction action,
                       bool indexed) -> std::variant<IndexStep, int> {
        auto next = transition(job.phase, event, facts);
        if (!next)
            return SQLITE_CONSTRAINT;
        auto updated = update_index(db, transfer::move(job), *next, indexed, transfer::move(stamp));
        if (auto* error = std::get_if<int>(&updated))
            return *error;
        return IndexStep{std::get<Job>(transfer::move(updated)), action, {}, true};
    };
    bool ready = job->value["indexes_ready"].get<bool>();
    if (!facts.published)
        return change(*transfer::move(job), facts, transfer::move(stamp), Event::Supersede,
                      IndexAction::stop, ready);
    auto binding = metadata::detail::read_binding(db, generation);
    if (auto* error = std::get_if<int>(&binding))
        return *error;
    auto observed = std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
    if (!observed || observed->provider != job->target_provider ||
        Json::parse(observed->json, nullptr, false) != job->value["profile"])
        return SQLITE_MISMATCH;
    if (report.is_null() && precommit(job->phase)) {
        auto recovered = transition(job->phase, Event::Recover, facts);
        if (!recovered)
            return SQLITE_CONSTRAINT;
        auto updated = update_index(db, *std::exchange(job, {}), *recovered, ready, stamp);
        if (auto* error = std::get_if<int>(&updated))
            return *error;
        job.emplace(std::get<Job>(transfer::move(updated)));
    }
    if (report.is_null() && job->phase == State::Committed)
        return change(*transfer::move(job), facts, transfer::move(stamp), Event::Index,
                      IndexAction::batch, ready);
    if (job->phase != State::Indexing)
        return SQLITE_CONSTRAINT;
    if (report.is_null())
        return IndexStep{*transfer::move(job), IndexAction::batch, {}, false};
    auto error = report["error"].get<std::string>();
    if (error.empty() && report["read_only"].get<bool>())
        error.assign("Memory index writer is unavailable");
    if (!error.empty())
        return IndexStep{*transfer::move(job), IndexAction::failure, transfer::move(error), false};
    if (report["pending"].get<std::uint64_t>() == 0) {
        facts.indexed = true;
        return change(*transfer::move(job), facts, transfer::move(stamp), Event::Indexed,
                      IndexAction::finish, true);
    }
    if (report["refreshed"].get<std::uint64_t>() == 0)
        return IndexStep{
            *transfer::move(job), IndexAction::failure,
            "Memory indexing made no progress; resume after repairing the embedding backend",
            false};
    return IndexStep{*transfer::move(job), IndexAction::batch, {}, false};
}
inline std::string index_receipt(IndexStep step) {
    auto action = step.action == IndexAction::batch     ? "batch"
                  : step.action == IndexAction::finish  ? "finish"
                  : step.action == IndexAction::failure ? "failure"
                                                        : "stop";
    return Json{{"action", action},
                {"job_json", std::exchange(step.job.original, {})},
                {"generation", std::exchange(step.job.candidate, {})},
                {"provider", std::exchange(step.job.target_provider, {})},
                {"error", transfer::move(step).error}}
        .dump();
}
inline std::variant<PausedJob, int> update_error(sqlite3* db, Job job, std::string diagnostic,
                                                 std::string stamp) {
    auto code = execute(
        db,
        "UPDATE memory_swap_jobs SET state_json=json_set(state_json,'$.error',?1),updated_at=?2 WHERE job_id=?3",
        {diagnostic, stamp, job.id});
    if (code != SQLITE_OK)
        return code;
    wire_json::put(&job.value, "error", diagnostic);
    auto observed = read_job(db, job.id, true);
    if (auto* error = std::get_if<int>(&observed))
        return *error;
    auto row = std::get<std::optional<Job>>(transfer::move(observed));
    if (!row || row->value != job.value)
        return SQLITE_CORRUPT;
    return PausedJob{*transfer::move(row), true};
}
// The worker owns this failure diagnostic, not a reconstructed mutable
// job. Reconcile current publication before modifying the durable row.
inline std::variant<PausedJob, int> record_failure(sqlite3* db, std::string id,
                                                   std::string expected, std::string diagnostic,
                                                   std::string stamp) {
    auto loaded = read_job(db, transfer::move(id), true);
    if (auto* error = std::get_if<int>(&loaded))
        return *error;
    auto job = std::get<std::optional<Job>>(transfer::move(loaded));
    if (!job)
        return SQLITE_NOTFOUND;
    if (auto code = canonical_job(db, &*job); code != SQLITE_OK)
        return code;
    if (job->original != expected || job->phase != State::Indexing)
        return SQLITE_CONSTRAINT;
    auto current = head(db);
    if (auto* error = std::get_if<int>(&current))
        return *error;
    auto generation = std::get<std::string>(transfer::move(current));
    Facts facts{generation == job->source, false, false, generation == job->candidate};
    if (auto next = transition(job->phase, Event::Supersede, facts)) {
        auto ready = job->value["indexes_ready"].get<bool>();
        auto updated = update_index(db, *transfer::move(job), *next, ready, transfer::move(stamp));
        if (auto* error = std::get_if<int>(&updated))
            return *error;
        return PausedJob{std::get<Job>(transfer::move(updated)), true};
    }
    if (job->value["paused"].get<bool>())
        return SQLITE_AUTH;
    return update_error(db, *transfer::move(job), transfer::move(diagnostic),
                        transfer::move(stamp));
}
struct RecoveryFault {
    Stage stage;
    int sqlite;
};
// A known cold provider refusal must not look like a successful idle
// job. Preserve the exact unpaused, still-published journal and record
// only its owned diagnostic. No retry, pause clear or generation effect.
inline std::variant<PausedJob, RecoveryFault> record_recovery_failure(sqlite3* db,
                                                                      RecoverySelection expected,
                                                                      std::string diagnostic,
                                                                      std::string stamp) {
    auto loaded = read_job(db, std::exchange(expected.id, {}), true);
    if (auto* error = std::get_if<int>(&loaded))
        return RecoveryFault{Stage::read, *error};
    auto job = std::get<std::optional<Job>>(transfer::move(loaded));
    if (!job || job->original != expected.row)
        return RecoveryFault{Stage::stale, SQLITE_CONSTRAINT};
    if (auto code = canonical_job(db, &*job); code != SQLITE_OK)
        return RecoveryFault{Stage::read, code};
    auto current = head(db);
    if (auto* error = std::get_if<int>(&current))
        return RecoveryFault{Stage::read, *error};
    auto generation = std::get<std::string>(transfer::move(current));
    if (generation != expected.head || job->value["paused"].get<bool>())
        return RecoveryFault{Stage::stale, SQLITE_CONSTRAINT};
    Facts facts{generation == job->source, false, false, generation == job->candidate};
    if (launch(job->phase, facts, false) != Launch::run)
        return RecoveryFault{Stage::stale, SQLITE_CONSTRAINT};
    const bool needs_source = precommit(job->phase) && !facts.published;
    if (needs_source && (!facts.source_current || !job->dreaming.empty()))
        return RecoveryFault{Stage::stale, SQLITE_CONSTRAINT};
    auto binding = metadata::detail::read_binding(db, generation);
    if (auto* error = std::get_if<int>(&binding))
        return RecoveryFault{Stage::read, *error};
    auto target = std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
    if (!target ||
        target->provider != (needs_source ? job->source_provider : job->target_provider) ||
        (!needs_source && Json::parse(target->json, nullptr, false) != job->value["profile"]))
        return RecoveryFault{Stage::guard, SQLITE_MISMATCH};
    auto updated =
        update_error(db, *transfer::move(job), transfer::move(diagnostic), transfer::move(stamp));
    if (auto* error = std::get_if<int>(&updated))
        return RecoveryFault{Stage::write, *error};
    return std::get<PausedJob>(transfer::move(updated));
}
// Scan under the actual catalogue transaction. Do not provision a
// migration table on an ordinary cold start, nor enter a foreign owner's
// unpublished candidate. Validate the complete pending set before writes.

inline std::variant<RecoveryPlan, RecoveryFault>
prepare_recovery(sqlite3* db, std::string stamp, std::optional<RecoveryScope> scope) {
    RecoveryPlan plan;
    bool present = false;
    auto code = exists(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1",
                       "memory_swap_jobs", &present);
    if (code != SQLITE_OK)
        return RecoveryFault{Stage::schema, code};
    if (!present)
        return plan;
    auto observed = head(db);
    if (auto* error = std::get_if<int>(&observed))
        return RecoveryFault{Stage::read, *error};
    auto generation = std::get<std::string>(transfer::move(observed));
    auto binding = metadata::detail::read_binding(db, generation);
    if (auto* error = std::get_if<int>(&binding))
        return RecoveryFault{Stage::read, *error};
    auto target = std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
    if (!target)
        return RecoveryFault{Stage::guard, SQLITE_MISMATCH};
    auto profile = Json::parse(target->json, nullptr, false);
    if (!valid_profile(&profile))
        return RecoveryFault{Stage::read, SQLITE_CORRUPT};
    if (scope && (scope->provider != target->provider ||
                  (scope->generation && *scope->generation != generation)))
        return RecoveryFault{Stage::guard, SQLITE_MISMATCH};
    auto prepared = statement(
        db,
        "SELECT job_id FROM memory_swap_jobs WHERE phase NOT IN ('complete','superseded') ORDER BY updated_at,job_id");
    if (auto* error = std::get_if<int>(&prepared))
        return RecoveryFault{Stage::read, *error};
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    std::vector<Job> stale;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        auto id = sqlite::column_text(stmt.get(), 0);
        if (!id.valid || !id.value)
            return RecoveryFault{Stage::read, SQLITE_CORRUPT};
        auto loaded = read_job(db, std::exchange(*id.value, {}), true);
        if (auto* error = std::get_if<int>(&loaded))
            return RecoveryFault{Stage::read, *error};
        auto job = std::get<std::optional<Job>>(transfer::move(loaded));
        if (!job)
            return RecoveryFault{Stage::read, SQLITE_CORRUPT};
        if (auto error = canonical_job(db, &*job); error != SQLITE_OK)
            return RecoveryFault{Stage::read, error};
        Facts facts{generation == job->source, false, false, generation == job->candidate};
        auto action = launch(job->phase, facts, job->value["paused"].get<bool>());
        if (action == Launch::ignore)
            continue;
        bool needs_source = precommit(job->phase) && !facts.published;
        if (needs_source && !job->dreaming.empty()) {
            plan.deferred.push_back({std::exchange(job->id, {}), RecoveryReason::foreign_owner});
            continue;
        }
        if (action == Launch::supersede) {
            stale.push_back(*transfer::move(job));
            continue;
        }
        if (needs_source) {
            bool target_allowed =
                scope && (scope->generation_targets ? std::ranges::find(*scope->generation_targets,
                                                                        job->target_provider) !=
                                                          scope->generation_targets->end()
                                                    : scope->provider == job->target_provider);
            if (!scope || !scope->allow_prepublication || !target_allowed ||
                target->provider != job->source_provider || scope->provider != target->provider) {
                plan.deferred.push_back(
                    {std::exchange(job->id, {}), RecoveryReason::prepublication});
                continue;
            }
            if (!scope->notice_free) {
                plan.deferred.push_back(
                    {std::exchange(job->id, {}), RecoveryReason::notice_required});
                continue;
            }
        } else if (scope && !scope->allow_index) {
            plan.deferred.push_back({std::exchange(job->id, {}), RecoveryReason::index_unmounted});
            continue;
        } else if (!facts.published || (scope && scope->provider != target->provider) ||
                   target->provider != job->target_provider || profile != job->value["profile"]) {
            plan.deferred.push_back({std::exchange(job->id, {}), RecoveryReason::target_binding});
            continue;
        }
        // Two runnable journals for one committed generation cannot both
        // own the same physical slot. Refuse atomically before supersession.
        if (plan.selected)
            return RecoveryFault{Stage::guard, SQLITE_CONSTRAINT};
        plan.selected.emplace(RecoverySelection{std::exchange(job->id, {}), generation,
                                                std::exchange(job->original, {}), needs_source});
    }
    if (code != SQLITE_DONE)
        return RecoveryFault{Stage::read, code};
    stmt.reset();
    for (auto job = stale.begin(); job != stale.end(); ++job) {
        Facts facts{generation == job->source, false, false, generation == job->candidate};
        auto next = transition(job->phase, Event::Supersede, facts);
        if (!next)
            return RecoveryFault{Stage::guard, SQLITE_CONSTRAINT};
        auto id = job->id;
        auto updated = update_launch(db, std::exchange(*job, {}), *next, stamp);
        if (auto* error = std::get_if<int>(&updated))
            return RecoveryFault{Stage::write, *error};
        plan.superseded.push_back(transfer::move(id));
    }
    return plan;
}
// The lexical adapter contributes text only. Independently verify each
// unarchived revision under the candidate's actual exclusive lease.
inline int verify_revisions(sqlite3* db, Json const* rows) {
    if (!rows->is_array())
        return SQLITE_MISUSE;
    auto prepared = statement(
        db,
        "SELECT document_id,revision,document_json,successors_json,reason FROM memory_revisions WHERE archived=0");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    std::size_t at = 0;
    int code;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        if (at == rows->size())
            return SQLITE_CONSTRAINT;
        auto const* row = &(*rows)[at++];
        if (!row->is_array() || row->size() != 6 ||
            sqlite3_column_type(stmt.get(), 1) != SQLITE_INTEGER ||
            !(*row)[1].is_number_integer() || (*row)[1] != sqlite3_column_int64(stmt.get(), 1))
            return SQLITE_CONSTRAINT;
        for (auto i : {0, 2, 3, 4}) {
            auto value = sqlite::column_text(stmt.get(), i);
            const auto index = static_cast<std::size_t>(i);
            if (!value.valid || !value.value || !(*row)[index].is_string() ||
                (*row)[index] != *value.value)
                return SQLITE_CONSTRAINT;
        }
    }
    if (code != SQLITE_DONE)
        return code;
    return at == rows->size() ? SQLITE_OK : SQLITE_CONSTRAINT;
}
inline int archive(sqlite3* db, Json rows, std::string stamp) {
    if (!rows.is_array())
        return SQLITE_MISUSE;
    for (auto row = rows.begin(); row != rows.end(); ++row) {
        if (!row->is_array() || row->size() != 6 || !(*row)[0].is_string() ||
            !(*row)[1].is_number_integer() || !(*row)[2].is_string() || !(*row)[3].is_string() ||
            !(*row)[4].is_string() || !((*row)[5].is_null() || (*row)[5].is_string()))
            return SQLITE_MISUSE;
        auto id = (*row)[0].get<std::string>();
        bool deleted = false;
        auto code = exists(db, "SELECT 1 FROM deleted_memories WHERE document_id=?1", id, &deleted);
        if (code != SQLITE_OK)
            return code;
        if (deleted)
            continue;
        auto revision = (*row)[1].dump(), doc = (*row)[2].get<std::string>(),
             successors = (*row)[3].get<std::string>(), reason = (*row)[4].get<std::string>();
        code = execute(db, "INSERT OR IGNORE INTO archive_records VALUES(?1,?2,?3,?4,?5,?6)",
                       {id, revision, doc, successors, reason, stamp}, true, false);
        if (code != SQLITE_OK)
            return code;
        if (!sqlite3_changes(db)) {
            bool present = false;
            if (code =
                    exists(db, "SELECT 1 FROM archive_records WHERE document_id=?1", id, &present);
                code != SQLITE_OK)
                return code;
            if (!present)
                return SQLITE_CONSTRAINT;
            continue;
        }
        if (!(*row)[5].is_string())
            return SQLITE_CORRUPT;
        auto body = (*row)[5].get<std::string>();
        code = execute(db, "INSERT INTO archive_fts VALUES(?1,?2)", {id, body}, false, true);
        if (code != SQLITE_OK)
            return code;
    }
    return SQLITE_OK;
}
inline std::variant<std::uint64_t, int> source_cursor(std::string root, std::string id) {
    generation::detail::Candidate source;
    if (source.open(root, id))
        return SQLITE_CANTOPEN;
    auto opened = generation::detail::open(source.path, true);
    if (auto* error = std::get_if<int>(&opened))
        return *error;
    auto db = std::get<sqlite::Database>(transfer::move(opened));
    auto guard = fence::detail::guard_state(db.get());
    if (auto* error = std::get_if<int>(&guard))
        return *error;
    if (std::get<std::optional<bool>>(guard) != false)
        return SQLITE_CONSTRAINT;
    auto prepared = statement(db.get(), "SELECT COALESCE(MAX(seq),0) FROM memory_change_log");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code != SQLITE_ROW)
        return code;
    auto value = sqlite3_column_int64(stmt.get(), 0);
    if (sqlite3_column_type(stmt.get(), 0) != SQLITE_INTEGER || value < 0)
        return SQLITE_CORRUPT;
    if (code = done(stmt.get()); code != SQLITE_OK)
        return code;
    return static_cast<std::uint64_t>(value);
}
inline int publish(sqlite3* db, std::string root, Job job, Json rows, std::string profile,
                   std::string stamp, Facts facts, std::string reviewed_report) {
    if (!can_publish(job.phase, facts) || job.candidate.empty() || job.verified.empty() ||
        job.source_digest.empty())
        return SQLITE_CONSTRAINT;
    auto profile_object = Json::parse(profile, nullptr, false);
    if (profile_object != job.value["profile"])
        return SQLITE_MISUSE;
    bool fenced = false, candidate = false;
    auto code =
        exists(db, "SELECT 1 FROM memory_settings WHERE key='frozen_generation' AND value=?1",
               job.source, &fenced);
    if (code != SQLITE_OK || !fenced)
        return code == SQLITE_OK ? SQLITE_CONSTRAINT : code;
    code = exists(
        db,
        "SELECT 1 FROM generations WHERE generation_id=?1 AND published_at IS NULL AND retired_at IS NULL AND collected=0",
        job.candidate, &candidate);
    if (code != SQLITE_OK || !candidate)
        return code == SQLITE_OK ? SQLITE_CONSTRAINT : code;
    auto cursor = source_cursor(transfer::move(root), job.source);
    if (auto* error = std::get_if<int>(&cursor))
        return *error;
    if (std::get<std::uint64_t>(cursor) != job.cursor)
        return SQLITE_CONSTRAINT;
    auto published = attempt::advance(attempt::State::Publishing, attempt::Event::Published);
    if (!reviewed_report.empty()) {
        if (!published)
            return SQLITE_CONSTRAINT;
        code = execute(
            db,
            "UPDATE dreaming_runs SET status=?5,updated_at=?1 WHERE run_id=?2 AND status='publishing' AND source_generation=?3 AND report_json=?4",
            {stamp, job.dreaming, job.source, reviewed_report, *published});
        if (code != SQLITE_OK)
            return code;
    } else if (!job.dreaming.empty()) {
        if (!published)
            return SQLITE_CONSTRAINT;
        auto report = job.value["report"].dump();
        if (code = execute(
                db,
                "UPDATE dreaming_runs SET status=?4,report_json=?1,updated_at=?2 WHERE run_id=?3 AND status='publishing'",
                {report, stamp, job.dreaming, *published});
            code != SQLITE_OK)
            return code;
    }
    if (code = archive(db, transfer::move(rows), stamp); code != SQLITE_OK)
        return code;
    if (code = execute(
            db,
            "UPDATE generations SET retired_at=?1 WHERE generation_id=?2 AND retired_at IS NULL AND collected=0",
            {stamp, job.source});
        code != SQLITE_OK)
        return code;
    if (code = execute(
            db,
            "UPDATE generations SET published_at=?1 WHERE generation_id=?2 AND published_at IS NULL",
            {stamp, job.candidate});
        code != SQLITE_OK)
        return code;
    if (code = execute(
            db, "UPDATE memory_head SET generation_id=?1 WHERE singleton=1 AND generation_id=?2",
            {job.candidate, job.source});
        code != SQLITE_OK)
        return code;
    if (code = execute(db, "INSERT INTO generation_bindings VALUES(?1,?2,?3)",
                       {job.candidate, job.target_provider, profile});
        code != SQLITE_OK)
        return code;
    if (code = execute(db, "INSERT OR REPLACE INTO memory_settings VALUES('active_l3_provider',?1)",
                       {job.target_provider});
        code != SQLITE_OK)
        return code;
    if (code = execute(db, "INSERT OR REPLACE INTO memory_settings VALUES('active_l3_profile',?1)",
                       {profile});
        code != SQLITE_OK)
        return code;
    auto actual = head(db);
    if (auto* error = std::get_if<int>(&actual))
        return *error;
    if (std::get<std::string>(actual) != job.candidate)
        return SQLITE_CORRUPT;
    auto next = transition(job.phase, Event::Commit, {false, true, true, true, false});
    if (!next)
        return SQLITE_CONSTRAINT;
    job.phase = *next;
    wire_json::put(&job.value, "phase", spelling(*next));
    if (!job.original.empty() && (job.dreaming.empty() || !reviewed_report.empty())) {
        // The exact-row publisher changes only its owned fields;
        // never round a wide opaque report through a JSON number.
        code = execute(
            db,
            "UPDATE memory_swap_jobs SET phase=?1,state_json=json_set(state_json,'$.phase',?1,'$.indexes_ready',json(?2)),updated_at=?3 WHERE job_id=?4",
            {spelling(*next), job.value["indexes_ready"].get<bool>() ? "true" : "false", stamp,
             job.id});
        if (code != SQLITE_OK)
            return code;
        auto observed = read_job(db, job.id, true);
        if (auto* error = std::get_if<int>(&observed))
            return *error;
        auto row = std::get<std::optional<Job>>(transfer::move(observed));
        return row && row->value == job.value ? SQLITE_OK : SQLITE_CORRUPT;
    }
    return write_job(db, transfer::move(job), stamp, false);
}
}
inline Receipt run(std::string root, unsigned action, std::string payload, std::string stamp,
                   unsigned event_number, unsigned flags) {
    using namespace detail;
    struct Transaction {
        Receipt receipt;
        metadata::detail::Connection connection;
        generation::detail::Candidate private_candidate;
        bool mutation = false, committing = false;
        Receipt finish(Stage stage, int code) {
            receipt.stage = stage;
            receipt.sqlite = code;
            receipt.system = connection.system;
            if (connection.db) {
                auto raw = connection.db.get();
                if (!sqlite3_get_autocommit(raw)) {
                    auto error = exec(raw, "ROLLBACK");
                    if (error != SQLITE_OK) {
                        receipt.cleanup = error;
                        if (mutation)
                            receipt.extent = Extent::unknown;
                    }
                } else if (committing && stage != Stage::complete)
                    receipt.extent = Extent::unknown;
                if (auto error = generation::detail::close(&connection.db);
                    error && !receipt.cleanup)
                    receipt.cleanup = error;
            }
            if (auto error = private_candidate.close(); error && !receipt.cleanup)
                receipt.cleanup = error;
            for (auto* fd : {&connection.directory, &connection.root})
                if (auto error = fd->close(); error && !receipt.cleanup)
                    receipt.cleanup = error;
            if (receipt.cleanup && stage == Stage::complete)
                receipt.stage = Stage::cleanup;
            return std::exchange(receipt, {});
        }
        Receipt finish(Stage stage) {
            return finish(transfer::move(stage), 0);
        }

        Receipt commit() {
            committing = true;
            auto code = exec(connection.db.get(), "COMMIT");
            if (code != SQLITE_OK)
                return finish(Stage::commit, code);
            receipt.extent = Extent::committed;
            return finish(Stage::complete);
        }
        Receipt transact(std::string root, unsigned action, std::string payload, std::string stamp,
                         unsigned event_number, unsigned flags) {
            if (root.empty() || !text(root) ||
                action > static_cast<unsigned>(Operation::recovery_failure) || flags > 7)
                return finish(Stage::input, SQLITE_MISUSE);
            auto op = static_cast<Operation>(action);
            bool writable = op != Operation::load && op != Operation::pending;
            if (writable && (stamp.empty() || !text(stamp)))
                return finish(Stage::input, SQLITE_MISUSE);
            std::optional<Job> job;
            std::optional<RecoverySelection> recovery_selection;
            Json envelope;
            if (op == Operation::publish) {
                wire_json::replace(&envelope, Json::parse(payload, nullptr, false));
                if (!envelope.is_object() || envelope.size() != 3 || !envelope.contains("job") ||
                    !envelope.contains("revisions") || !envelope["revisions"].is_array() ||
                    !envelope.contains("profile_json") || !envelope["profile_json"].is_string())
                    return finish(Stage::input, SQLITE_MISUSE);
                auto parsed = decode(std::exchange(envelope["job"], {}));
                if (parsed)
                    job.emplace(*transfer::move(parsed));
                if (!job || job->candidate.empty())
                    return finish(Stage::input, SQLITE_MISUSE);
                if (auto code = private_candidate.open(root, job->candidate)) {
                    connection.system = code;
                    return finish(Stage::candidate);
                }
                if (auto code = private_candidate.lock()) {
                    connection.system = code;
                    return finish(Stage::candidate);
                }
                auto opened = generation::detail::open(private_candidate.path, true);
                if (auto* error = std::get_if<int>(&opened))
                    return finish(Stage::candidate, *error);
                auto db = std::get<sqlite::Database>(transfer::move(opened));
                auto guard = fence::detail::guard_state(db.get());
                if (auto* error = std::get_if<int>(&guard))
                    return finish(Stage::candidate, *error);
                if (std::get<std::optional<bool>>(guard) != true)
                    return finish(Stage::candidate, SQLITE_CORRUPT);
                if (auto code = verify_revisions(db.get(), &envelope["revisions"]);
                    code != SQLITE_OK)
                    return finish(Stage::archive, code);
            } else if (op == Operation::create || op == Operation::save ||
                       op == Operation::reserve || op == Operation::advance) {
                auto parsed = decode_job(std::exchange(payload, {}));
                if (parsed)
                    job.emplace(*transfer::move(parsed));
                if (!job)
                    return finish(Stage::input, SQLITE_MISUSE);
            } else if ((op == Operation::load || op == Operation::pause) && !identifier(payload))
                return finish(Stage::input, SQLITE_MISUSE);
            if (op == Operation::launch_prepare || op == Operation::launch_claim) {
                wire_json::replace(&envelope, Json::parse(payload, nullptr, false));
                if (!envelope.is_object())
                    return finish(Stage::input, SQLITE_MISUSE);
                auto id = string(&envelope, "job_id");
                if (!id || !identifier(*id) || !envelope.contains("resume") ||
                    !envelope["resume"].is_boolean() ||
                    (op == Operation::launch_prepare ? envelope.size() != 2 && envelope.size() != 4
                                                     : envelope.size() != 6))
                    return finish(Stage::input, SQLITE_MISUSE);
                if (op == Operation::launch_prepare && envelope.size() == 4) {
                    auto current = string(&envelope, "head"), token = string(&envelope, "job_json");
                    if (envelope["resume"].get<bool>() || !current || !identifier(*current) ||
                        !token || token->empty())
                        return finish(Stage::input, SQLITE_MISUSE);
                    recovery_selection.emplace(
                        RecoverySelection{*id, *transfer::move(current), *transfer::move(token)});
                }
                if (op == Operation::launch_claim) {
                    auto current = string(&envelope, "head"), token = string(&envelope, "job_json"),
                         target = string(&envelope, "target_provider");
                    if (!current || !identifier(*current) || !token || token->empty() || !target ||
                        target->empty() || !text(*target) || !envelope.contains("profile") ||
                        !valid_profile(&envelope["profile"]))
                        return finish(Stage::input, SQLITE_MISUSE);
                }
            }
            if (op == Operation::index_step) {
                wire_json::replace(&envelope, Json::parse(payload, nullptr, false));
                if (!envelope.is_object() || envelope.size() != 3 || !envelope.contains("report"))
                    return finish(Stage::input, SQLITE_MISUSE);
                auto id = string(&envelope, "job_id"), expected = string(&envelope, "job_json");
                if (!id || !identifier(*id) || !expected)
                    return finish(Stage::input, SQLITE_MISUSE);
                auto const* report = &envelope["report"];
                if (!report->is_null()) {
                    if (expected->empty() || !report->is_object() || report->size() != 4 ||
                        !string(report, "error") || !report->contains("read_only") ||
                        !(*report)["read_only"].is_boolean() || !report->contains("pending") ||
                        !(*report)["pending"].is_number_unsigned() ||
                        !report->contains("refreshed") ||
                        !(*report)["refreshed"].is_number_unsigned())
                        return finish(Stage::input, SQLITE_MISUSE);
                }
            }
            if (op == Operation::failure_record || op == Operation::recovery_failure) {
                wire_json::replace(&envelope, Json::parse(payload, nullptr, false));
                if (!envelope.is_object() ||
                    envelope.size() != (op == Operation::recovery_failure ? 4 : 3))
                    return finish(Stage::input, SQLITE_MISUSE);
                auto id = string(&envelope, "job_id"), expected = string(&envelope, "job_json"),
                     diagnostic = string(&envelope, "error");
                if (!id || !identifier(*id) || !expected || expected->empty() || !diagnostic ||
                    diagnostic->empty() || !text(*diagnostic))
                    return finish(Stage::input, SQLITE_MISUSE);
                if (op == Operation::recovery_failure) {
                    auto current = string(&envelope, "head");
                    if (!current || !identifier(*current))
                        return finish(Stage::input, SQLITE_MISUSE);
                    recovery_selection.emplace(RecoverySelection{
                        *transfer::move(id), *transfer::move(current), *transfer::move(expected)});
                }
            }
            std::optional<RecoveryScope> recovery_scope;
            if (op == Operation::recovery_prepare && !payload.empty()) {
                auto scope = Json::parse(payload, nullptr, false);
                if (!scope.is_object() ||
                    (scope.size() != 2 && scope.size() != 4 && scope.size() != 6) ||
                    !scope.contains("notice_free") || !scope["notice_free"].is_boolean())
                    return finish(Stage::input, SQLITE_MISUSE);
                auto provider = string(&scope, "provider");
                if (!provider || !valid_provider_id(*provider))
                    return finish(Stage::input, SQLITE_MISUSE);
                recovery_scope.emplace(
                    RecoveryScope{*transfer::move(provider), scope["notice_free"].get<bool>()});
                if (scope.size() >= 4) {
                    auto generation = string(&scope, "generation");
                    if (!generation || !identifier(*generation) ||
                        !scope.contains("allow_prepublication") ||
                        !scope["allow_prepublication"].is_boolean())
                        return finish(Stage::input, SQLITE_MISUSE);
                    recovery_scope->generation.emplace(*transfer::move(generation));
                    recovery_scope->allow_prepublication =
                        scope["allow_prepublication"].get<bool>();
                }
                if (scope.size() == 6) {
                    if (!scope.contains("allow_index") || !scope["allow_index"].is_boolean() ||
                        !scope.contains("generation_targets") ||
                        !scope["generation_targets"].is_array() ||
                        scope["generation_targets"].size() > 64)
                        return finish(Stage::input, SQLITE_MISUSE);
                    recovery_scope->allow_index = scope["allow_index"].get<bool>();
                    recovery_scope->generation_targets.emplace();
                    for (auto item_it = (scope["generation_targets"]).begin();
                         item_it != (scope["generation_targets"]).end(); ++item_it) {
                        auto* item = &*item_it;
                        if (!item->is_string())
                            return finish(Stage::input, SQLITE_MISUSE);
                        auto id = item->get<std::string>();
                        if (!valid_provider_id(id) ||
                            std::ranges::find(*recovery_scope->generation_targets, id) !=
                                recovery_scope->generation_targets->end())
                            return finish(Stage::input, SQLITE_MISUSE);
                        recovery_scope->generation_targets->push_back(transfer::move(id));
                    }
                }
            }
            if (!connection.open(root, writable))
                return finish(Stage::open, connection.code);
            auto db = connection.db.get();
            if (op == Operation::initialize) {
                if (auto code = sqlite3_busy_timeout(db, 250); code != SQLITE_OK)
                    return finish(Stage::open, code);
            }
            auto code =
                exec(db, writable && op != Operation::initialize ? "BEGIN IMMEDIATE" : "BEGIN");
            if (code != SQLITE_OK)
                return finish(Stage::begin, code);
            if (writable && op != Operation::initialize) {
                if (code = sqlite3_busy_timeout(db, 0); code != SQLITE_OK)
                    return finish(Stage::begin, code);
            }

            if (op == Operation::initialize) {
                // Status/recovery observation frequently attaches this facade while
                // an existing job is writing. Existing DDL is a read-only admission.
                bool exists_table = false;
                code = exists(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1",
                              "memory_swap_jobs", &exists_table);
                if (code != SQLITE_OK)
                    return finish(Stage::schema, code);
                if (!exists_table) {
                    if (code = exec(db, "ROLLBACK"); code != SQLITE_OK)
                        return finish(Stage::begin, code);
                    if (code = exec(db, "BEGIN IMMEDIATE"); code != SQLITE_OK)
                        return finish(Stage::begin, code);
                    if (code = sqlite3_busy_timeout(db, 0); code != SQLITE_OK)
                        return finish(Stage::begin, code);
                    mutation = true;
                    if (code = exec(db, schema); code != SQLITE_OK)
                        return finish(Stage::schema, code);
                }
                auto shape = statement(
                    db,
                    "SELECT job_id,phase,source_generation,candidate_generation,state_json,updated_at FROM memory_swap_jobs LIMIT 0");
                if (auto* error = std::get_if<int>(&shape))
                    return finish(Stage::schema, *error);
                std::get<sqlite::Statement>(shape).reset();
                return exists_table ? finish(Stage::complete) : commit();
            }
            if (op == Operation::launch_prepare || op == Operation::launch_claim) {
                mutation = true;
                auto id = envelope["job_id"].get<std::string>();
                auto resume = envelope["resume"].get<bool>();
                auto value =
                    op == Operation::launch_prepare
                        ? prepare_launch(db, transfer::move(id), resume, transfer::move(stamp),
                                         transfer::move(recovery_selection))
                        : claim_launch(
                              db, transfer::move(id), resume, envelope["head"].get<std::string>(),
                              envelope["job_json"].get<std::string>(),
                              envelope["target_provider"].get<std::string>(),
                              std::exchange(envelope["profile"], {}), transfer::move(stamp));
                if (auto* error = std::get_if<int>(&value))
                    return finish(
                        *error == SQLITE_NOTFOUND || *error == SQLITE_CORRUPT ? Stage::read
                        : *error == SQLITE_AUTH || *error == SQLITE_MISMATCH  ? Stage::guard
                        : *error == SQLITE_CONSTRAINT                         ? Stage::stale
                                                                              : Stage::write,
                        *error);
                auto plan = std::get<LaunchPlan>(transfer::move(value));
                bool changed = plan.changed;
                receipt.jobs.push_back(launch_receipt(transfer::move(plan)));
                return changed ? commit() : finish(Stage::complete);
            }
            if (op == Operation::index_step) {
                mutation = true;
                auto result =
                    index_step(db, envelope["job_id"].get<std::string>(),
                               envelope["job_json"].get<std::string>(),
                               std::exchange(envelope["report"], {}), transfer::move(stamp));
                if (auto* error = std::get_if<int>(&result))
                    return finish(
                        *error == SQLITE_NOTFOUND || *error == SQLITE_CORRUPT ? Stage::read
                        : *error == SQLITE_AUTH || *error == SQLITE_MISMATCH  ? Stage::guard
                        : *error == SQLITE_CONSTRAINT                         ? Stage::stale
                                                                              : Stage::write,
                        *error);
                auto step = std::get<IndexStep>(transfer::move(result));
                bool changed = step.changed;
                receipt.jobs.push_back(index_receipt(transfer::move(step)));
                return changed ? commit() : finish(Stage::complete);
            }
            if (op == Operation::recovery_prepare) {
                mutation = true;
                auto result =
                    prepare_recovery(db, transfer::move(stamp), transfer::move(recovery_scope));
                if (auto* error = std::get_if<RecoveryFault>(&result))
                    return finish(error->stage, error->sqlite);
                receipt.recovery.emplace(std::get<RecoveryPlan>(transfer::move(result)));
                return receipt.recovery->superseded.empty() ? finish(Stage::complete) : commit();
            }
            if (op == Operation::recovery_failure) {
                mutation = true;
                auto result = record_recovery_failure(db, *transfer::move(recovery_selection),
                                                      envelope["error"].get<std::string>(),
                                                      transfer::move(stamp));
                if (auto* error = std::get_if<RecoveryFault>(&result))
                    return finish(error->stage, error->sqlite);
                receipt.jobs.push_back(std::get<PausedJob>(transfer::move(result)).job.original);
                return commit();
            }
            if (op == Operation::failure_record) {
                mutation = true;
                auto result =
                    record_failure(db, envelope["job_id"].get<std::string>(),
                                   envelope["job_json"].get<std::string>(),
                                   envelope["error"].get<std::string>(), transfer::move(stamp));
                if (auto* error = std::get_if<int>(&result))
                    return finish(
                        *error == SQLITE_NOTFOUND || *error == SQLITE_CORRUPT  ? Stage::read
                        : *error == SQLITE_CONSTRAINT                          ? Stage::stale
                        : (*error == SQLITE_AUTH || *error == SQLITE_MISMATCH) ? Stage::guard
                                                                               : Stage::write,
                        *error);
                receipt.jobs.push_back(std::get<PausedJob>(transfer::move(result)).job.original);
                return commit();
            }
            if (op == Operation::pause) {
                mutation = true; // a failed readback must roll back the possible write
                auto result = pause_job(db, transfer::move(payload), transfer::move(stamp));
                if (auto* error = std::get_if<int>(&result))
                    return finish(*error == SQLITE_NOTFOUND || *error == SQLITE_CORRUPT
                                      ? Stage::read
                                  : *error == SQLITE_AUTH ? Stage::guard
                                                          : Stage::write,
                                  *error);
                auto value = std::get<PausedJob>(transfer::move(result));
                receipt.jobs.push_back(std::exchange(value.job.original, {}));
                return value.changed ? commit() : finish(Stage::complete);
            }
            if (op == Operation::load) {
                auto row = read_job(db, payload);
                if (auto* error = std::get_if<int>(&row))
                    return finish(Stage::read, *error);
                auto existing = std::get<std::optional<Job>>(transfer::move(row));
                if (!existing)
                    return finish(Stage::read, SQLITE_NOTFOUND);
                receipt.jobs.push_back(existing->value.dump());
                return finish(Stage::complete);
            }
            if (op == Operation::pending) {
                // One snapshot for ids and their state; no second connection or
                // re-observation after returning to the facade.
                auto prepared = statement(
                    db,
                    "SELECT job_id FROM memory_swap_jobs WHERE phase NOT IN ('complete','superseded') ORDER BY updated_at");
                if (auto* error = std::get_if<int>(&prepared))
                    return finish(Stage::read, *error);
                auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
                for (;;) {
                    code = sqlite3_step(stmt.get());
                    if (code != SQLITE_ROW)
                        break;
                    auto id = sqlite::column_text(stmt.get(), 0);
                    if (!id.valid || !id.value) {
                        stmt.reset();
                        return finish(Stage::read, SQLITE_CORRUPT);
                    }
                    auto row = read_job(db, std::exchange(*id.value, {}));
                    if (auto* error = std::get_if<int>(&row)) {
                        stmt.reset();
                        return finish(Stage::read, *error);
                    }
                    auto existing = std::get<std::optional<Job>>(transfer::move(row));
                    if (!existing) {
                        stmt.reset();
                        return finish(Stage::read, SQLITE_CORRUPT);
                    }
                    receipt.jobs.push_back(existing->value.dump());
                }
                stmt.reset();
                return finish(code == SQLITE_DONE ? Stage::complete : Stage::read,
                              code == SQLITE_DONE ? SQLITE_OK : code);
            }
            auto stored = read_job(db, job->id);
            if (auto* error = std::get_if<int>(&stored))
                return finish(Stage::read, *error);
            auto old = std::get<std::optional<Job>>(transfer::move(stored));
            if (op == Operation::create) {
                if (old || job->phase != State::Preparing || !job->candidate.empty())
                    return finish(Stage::stale, SQLITE_CONSTRAINT);
            } else if (!old || !stable(&*old, &*job) || old->phase != job->phase)
                return finish(Stage::stale, SQLITE_CONSTRAINT);
            auto actual = head(db);
            if (auto* error = std::get_if<int>(&actual))
                return finish(Stage::read, *error);
            auto generation = std::get<std::string>(transfer::move(actual));
            Facts facts{generation == job->source, bool(flags & 1), bool(flags & 2),
                        generation == job->candidate, bool(flags & 4)};
            if (op == Operation::create) {
                if (!facts.source_current)
                    return finish(Stage::guard, SQLITE_CONSTRAINT);
                auto binding = metadata::detail::read_binding(db, job->source);
                if (auto* error = std::get_if<int>(&binding))
                    return finish(Stage::read, *error);
                auto observed =
                    std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
                if (observed && observed->provider != job->source_provider)
                    return finish(Stage::guard, SQLITE_CONSTRAINT);
            } else if (op == Operation::reserve) {
                if (!facts.source_current || job->phase != State::Copying ||
                    job->candidate.empty() || old->candidate == job->candidate)
                    return finish(Stage::guard, SQLITE_CONSTRAINT);
                mutation = true;
                if (code = execute(db, "INSERT INTO generations VALUES(?1,?2,NULL,NULL,0)",
                                   {job->candidate, stamp});
                    code != SQLITE_OK)
                    return finish(Stage::write, code);
            } else if (op == Operation::advance) {
                if (event_number >= events.size() ||
                    static_cast<Event>(event_number) == Event::Commit)
                    return finish(Stage::input, SQLITE_MISUSE);
                auto command = static_cast<Event>(event_number);
                if (old->candidate != job->candidate) {
                    bool reserved = false;
                    if (command != Event::Snapshot || job->candidate.empty())
                        return finish(Stage::stale, SQLITE_CONSTRAINT);
                    if (code = exists(
                            db,
                            "SELECT 1 FROM generations WHERE generation_id=?1 AND published_at IS NULL AND collected=0",
                            job->candidate, &reserved);
                        code != SQLITE_OK)
                        return finish(Stage::read, code);
                    if (!reserved)
                        return finish(Stage::guard, SQLITE_CONSTRAINT);
                }
                auto next = transition(job->phase, command, facts);
                if (!next)
                    return finish(Stage::guard, SQLITE_CONSTRAINT);
                job->phase = *next;
                wire_json::put(&job->value, "phase", spelling(*next));
                wire_json::put(&job->value, "error", "");
            } else if (old->candidate != job->candidate)
                return finish(Stage::stale, SQLITE_CONSTRAINT);
            if (op == Operation::publish) {
                if (old->verified != job->verified || old->source_digest != job->source_digest ||
                    old->cursor != job->cursor || old->dreaming != job->dreaming)
                    return finish(Stage::stale, SQLITE_CONSTRAINT);
                mutation = true;
                auto code = publish(db, root, *job, std::exchange(envelope["revisions"], {}),
                                    envelope["profile_json"].get<std::string>(), stamp, facts, {});
                if (code != SQLITE_OK)
                    return finish(Stage::write, code);
                auto current = read_job(db, job->id);
                if (auto* error = std::get_if<int>(&current))
                    return finish(Stage::read, *error);
                auto observed = std::get<std::optional<Job>>(transfer::move(current));
                if (!observed)
                    return finish(Stage::read, SQLITE_CORRUPT);
                job.emplace(*transfer::move(observed));
            } else {
                mutation = true;
                if (code = write_job(db, *job, stamp, op == Operation::create); code != SQLITE_OK)
                    return finish(Stage::write, code);
            }
            receipt.jobs.push_back(job->value.dump());
            return commit();
        }
    };
    return Transaction{}.transact(transfer::move(root), action, transfer::move(payload),
                                  transfer::move(stamp), event_number, flags);
}
}
