#pragma once
#include "memory_swap_store.hpp"
#include "generation_data.hpp"
#include "generation_fence.hpp"
#include <lease/lease.hpp>
#include <openssl/rand.h>

namespace pal::native_v1::memory::precommit {
enum class Action { capture, copied, replay, verify, publish };
enum class Stage {
    complete,
    input,
    entropy,
    admission,
    snapshot,
    replay,
    profile,
    source_proof,
    candidate_proof,
    fence,
    settlement,
    cleanup
};
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    swap::Receipt admission{}, settlement{};
    std::optional<data::Receipt> effect{}, source{}, candidate{};
    std::string job;
};
namespace detail {
using swap::Json;
using swap::State;
using swap::Event;
using swap::detail::Job;
using swap::detail::RecoveryFault;
using swap::detail::execute;
using swap::detail::exists;
using swap::detail::read_job;
using swap::detail::head;
using swap::detail::canonical_job;
using swap::detail::identifier;
using swap::detail::text;
using catalogue::detail::exec;
using Result = std::variant<Job, RecoveryFault>;
inline RecoveryFault fault(swap::Stage stage, int code) {
    return {stage, code};
}
// One catalogue transaction per receipt. No physical provider call or
// backup is performed under the catalogue writer transaction.
template <class Fn> inline swap::Receipt transaction(std::string root, bool writing, Fn fn) {
    swap::Receipt receipt;
    metadata::detail::Connection connection;
    bool committing = false;
    auto finish = [&](swap::Stage stage, int code = 0) -> swap::Receipt {
        receipt.stage = stage;
        receipt.sqlite = code;
        receipt.system = connection.system;
        if (connection.db) {
            auto db = connection.db.get();
            if (!sqlite3_get_autocommit(db)) {
                if (auto error = exec(db, "ROLLBACK"); error != SQLITE_OK) {
                    receipt.cleanup = error;
                    if (writing)
                        receipt.extent = swap::Extent::unknown;
                }
            } else if (committing && stage != swap::Stage::complete)
                receipt.extent = swap::Extent::unknown;
            if (auto error = generation::detail::close(connection.db); error && !receipt.cleanup)
                receipt.cleanup = error;
        }
        for (auto* fd : {&connection.directory, &connection.root})
            if (auto error = fd->close(); error && !receipt.cleanup)
                receipt.cleanup = error;
        if (receipt.cleanup && stage == swap::Stage::complete)
            receipt.stage = swap::Stage::cleanup;
        return std::move(receipt);
    };
    if (!connection.open(root, writing))
        return finish(swap::Stage::open, connection.code);
    auto db = connection.db.get();
    auto code = exec(db, writing ? "BEGIN IMMEDIATE" : "BEGIN");
    if (code != SQLITE_OK)
        return finish(swap::Stage::begin, code);
    if (writing && (code = sqlite3_busy_timeout(db, 0)) != SQLITE_OK)
        return finish(swap::Stage::begin, code);
    auto value = fn(db);
    if (auto* error = std::get_if<RecoveryFault>(&value))
        return finish(error->stage, error->sqlite);
    receipt.jobs.push_back(std::move(std::get<Job>(value).original));
    if (writing) {
        committing = true;
        if ((code = exec(db, "COMMIT")) != SQLITE_OK)
            return finish(swap::Stage::commit, code);
        receipt.extent = swap::Extent::committed;
    }
    return finish(swap::Stage::complete);
}
inline bool ok(swap::Receipt const& value, bool writing) noexcept {
    return value.stage == swap::Stage::complete && !value.system && !value.sqlite &&
           !value.cleanup && value.jobs.size() == 1 &&
           value.extent == (writing ? swap::Extent::committed : swap::Extent::not_applied);
}
inline std::optional<Job> observed(swap::Receipt const& receipt) {
    if (receipt.jobs.size() != 1)
        return {};
    auto job = swap::detail::decode_job(receipt.jobs[0]);
    if (job)
        job->original = receipt.jobs[0];
    return job;
}
inline Result admit(sqlite3* db, Action action, std::string id, std::string source,
                    std::string candidate, std::string expected = {}) {
    auto loaded = read_job(db, std::move(id), true);
    if (auto* error = std::get_if<int>(&loaded))
        return fault(swap::Stage::read, *error);
    auto job = std::get<std::optional<Job>>(std::move(loaded));
    if (!job)
        return fault(swap::Stage::read, SQLITE_NOTFOUND);
    if (!expected.empty() && job->original != expected)
        return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    if (auto code = canonical_job(db, *job); code != SQLITE_OK)
        return fault(swap::Stage::read, code);
    if (job->source != source)
        return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    if (job->value["paused"].get<bool>() || !job->dreaming.empty())
        return fault(swap::Stage::guard, SQLITE_AUTH);
    auto current = head(db);
    if (auto* error = std::get_if<int>(&current))
        return fault(swap::Stage::read, *error);
    if (std::get<std::string>(current) != source)
        return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    auto binding = metadata::detail::read_binding(db, source);
    if (auto* error = std::get_if<int>(&binding))
        return fault(swap::Stage::read, *error);
    auto selected = std::get<std::optional<metadata::detail::Binding>>(std::move(binding));
    if (!selected || selected->provider != job->source_provider)
        return fault(swap::Stage::guard, SQLITE_MISMATCH);
    if (action == Action::capture && candidate.empty()) {
        if (!swap::precommit(job->phase))
            return fault(swap::Stage::guard, SQLITE_CONSTRAINT);
    } else {
        if (candidate.empty() || candidate != job->candidate)
            return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
        auto phase = (action == Action::capture || action == Action::copied)
                         ? State::Copying
                         : (action == Action::publish ? State::Ready : State::CatchingUp);
        if (job->phase != phase)
            return fault(swap::Stage::guard, SQLITE_CONSTRAINT);
        if (auto code = data::detail::registered(db, candidate, true); code != SQLITE_OK)
            return fault(swap::Stage::candidate, code);
    }
    return std::move(*job);
}
inline Result readback(sqlite3* db, Job job) {
    auto loaded = read_job(db, job.id, true);
    if (auto* error = std::get_if<int>(&loaded))
        return fault(swap::Stage::read, *error);
    auto row = std::get<std::optional<Job>>(std::move(loaded));
    if (!row || row->value != job.value)
        return fault(swap::Stage::read, SQLITE_CORRUPT);
    return std::move(*row);
}
inline Result reserve(sqlite3* db, Job job, std::string candidate, std::string stamp) {
    swap::Facts facts{true, false, false, false, false};
    auto phase = std::optional<State>(job.phase);
    if (*phase != State::Preparing)
        phase = swap::transition(*phase, Event::Retry, facts);
    if (phase)
        phase = swap::transition(*phase, Event::Snapshot, facts);
    if (!phase || candidate == job.candidate || candidate == job.source)
        return fault(swap::Stage::guard, SQLITE_CONSTRAINT);
    auto code =
        execute(db, "INSERT INTO generations VALUES(?1,?2,NULL,NULL,0)", {candidate, stamp});
    if (code != SQLITE_OK)
        return fault(swap::Stage::write, code);
    code = execute(
        db,
        "UPDATE memory_swap_jobs SET phase=?1,candidate_generation=?2,state_json=json_set(state_json,'$.phase',?1,'$.candidate_generation',?2,'$.cursor',0,'$.verified_digest','','$.source_digest','','$.indexes_ready',json('false'),'$.error',''),updated_at=?3 WHERE job_id=?4",
        {swap::spelling(*phase), candidate, stamp, job.id});
    if (code != SQLITE_OK)
        return fault(swap::Stage::write, code);
    job.value["phase"] = swap::spelling(*phase);
    job.value["candidate_generation"] = candidate;
    job.value["cursor"] = 0;
    job.value["verified_digest"] = "";
    job.value["source_digest"] = "";
    job.value["indexes_ready"] = false;
    job.value["error"] = "";
    return readback(db, std::move(job));
}
inline Result settle_cursor(sqlite3* db, Job job, std::uint64_t cursor, std::string stamp) {
    if (cursor < job.cursor)
        return fault(swap::Stage::guard, SQLITE_CONSTRAINT);
    auto code = execute(
        db,
        "UPDATE memory_swap_jobs SET state_json=json_set(state_json,'$.cursor',json(?1)),updated_at=?2 WHERE job_id=?3",
        {std::to_string(cursor), stamp, job.id});
    if (code != SQLITE_OK)
        return fault(swap::Stage::write, code);
    job.value["cursor"] = cursor;
    return readback(db, std::move(job));
}
inline Result settle_phase(sqlite3* db, Job job, Event event, swap::Facts facts, std::string digest,
                           std::string stamp) {
    auto phase = swap::transition(job.phase, event, facts);
    if (!phase)
        return fault(swap::Stage::guard, SQLITE_CONSTRAINT);
    int code;
    if (event == Event::Verified) {
        code = execute(
            db,
            "UPDATE memory_swap_jobs SET phase=?1,state_json=json_set(state_json,'$.phase',?1,'$.source_digest',?2,'$.verified_digest',?2,'$.error',''),updated_at=?3 WHERE job_id=?4",
            {swap::spelling(*phase), digest, stamp, job.id});
        job.value["source_digest"] = digest;
        job.value["verified_digest"] = digest;
    } else
        code = execute(
            db,
            "UPDATE memory_swap_jobs SET phase=?1,state_json=json_set(state_json,'$.phase',?1,'$.error',''),updated_at=?2 WHERE job_id=?3",
            {swap::spelling(*phase), stamp, job.id});
    if (code != SQLITE_OK)
        return fault(swap::Stage::write, code);
    job.value["phase"] = swap::spelling(*phase);
    job.value["error"] = "";
    return readback(db, std::move(job));
}
inline std::optional<std::string> candidate_id() {
    std::array<unsigned char, 16> random{};
    if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1)
        return {};
    constexpr char digits[] = "0123456789abcdef";
    std::string id = "gen_";
    id.reserve(36);
    for (auto octet : random) {
        id.push_back(digits[octet >> 4]);
        id.push_back(digits[octet & 15]);
    }
    return id;
}
inline bool data_ok(data::Receipt const& value, bool writing) noexcept {
    return value.stage == data::Stage::complete && !value.system && !value.sqlite &&
           !value.crypto && !value.cleanup &&
           value.candidate == (writing ? data::Extent::committed : data::Extent::not_applied) &&
           value.catalogue == data::Extent::not_applied;
}
inline int profile(sqlite3* db, Json expected) {
    auto prepared = metadata::detail::statement(
        db, "SELECT profile_json FROM memory_embedding_space WHERE singleton=1");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(std::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code != SQLITE_ROW)
        return code == SQLITE_DONE ? SQLITE_NOTFOUND : code;
    auto raw = sqlite::column_text(stmt.get(), 0);
    if (!raw.valid || !raw.value)
        return SQLITE_CORRUPT;
    if ((code = metadata::detail::done(stmt.get())) != SQLITE_OK)
        return code;
    auto actual = metadata::detail::parse_profile(db, std::move(*raw.value)),
         wanted = metadata::detail::parse_profile(db, expected.dump());
    auto* left = std::get_if<metadata::Profile>(&actual);
    auto* right = std::get_if<metadata::Profile>(&wanted);
    return left && right && *left == *right ? SQLITE_OK : SQLITE_MISMATCH;
}
}
// The generic entry admits capture/copy/replay only. Verify is called by
// the actual still-held native fence member, never a caller's boolean.
inline Receipt
run(std::string root, Action action, std::string id, std::string source, std::string candidate,
    std::string stamp,
    std::optional<lease::access::shared_access<active_fence::Owner const>> fence_access = {},
    std::string expected = {}) {
    using namespace detail;
    Receipt result;
    auto fail = [&](Stage stage, int system = 0, int sqlite = 0) {
        result.stage = stage;
        result.system = system;
        result.sqlite = sqlite;
        return std::move(result);
    };
    if (static_cast<unsigned>(action) > static_cast<unsigned>(Action::verify) || root.empty() ||
        !text(root) || !identifier(id) || !identifier(source) || stamp.empty() || !text(stamp) ||
        (action == Action::capture ? !candidate.empty()
                                   : (!identifier(candidate) || candidate == source)))
        return fail(Stage::input);
    if (action == Action::verify && (!fence_access || !(*fence_access)->owns(root, source)))
        return fail(Stage::fence);
    if (action == Action::capture) {
        auto identity = candidate_id();
        if (!identity)
            return fail(Stage::entropy);
        result.admission = transaction(root, true, [&](sqlite3* db) -> Result {
            auto value = admit(db, action, id, source, {}, expected);
            if (auto* error = std::get_if<RecoveryFault>(&value))
                return *error;
            return reserve(db, std::get<Job>(std::move(value)), *identity, stamp);
        });
        if (!ok(result.admission, true))
            return fail(Stage::admission);
    } else {
        result.admission = transaction(root, false, [&](sqlite3* db) {
            return admit(db, action, id, source, candidate, expected);
        });
        if (!ok(result.admission, false))
            return fail(Stage::admission);
    }
    auto job = observed(result.admission);
    if (!job)
        return fail(Stage::admission);
    candidate = job->candidate;
    if (action == Action::capture || action == Action::replay) {
        auto physical =
            action == Action::capture ? data::Operation::snapshot : data::Operation::replay;
        result.effect =
            data::run(root, static_cast<unsigned>(physical), source, candidate, job->cursor, stamp);
        if (!data_ok(*result.effect, true) ||
            (action == Action::capture && !result.effect->created))
            return fail(action == Action::capture ? Stage::snapshot : Stage::replay);
        result.settlement = transaction(root, true, [&](sqlite3* db) -> Result {
            auto value = admit(db, action, id, source, candidate, job->original);
            if (auto* error = std::get_if<RecoveryFault>(&value))
                return *error;
            return settle_cursor(db, std::get<Job>(std::move(value)), result.effect->cursor, stamp);
        });
    } else {
        // An actual target writer lease covers the provider profile check and
        // the subsequent exact durable phase settlement.
        data::detail::Files target;
        auto finish_target = [&](Stage stage, int system = 0, int sqlite = 0) -> Receipt {
            if (auto error = target.close()) {
                result.cleanup = error;
                if (stage == Stage::complete)
                    stage = Stage::cleanup;
            }
            return fail(stage, system, sqlite);
        };
        if (auto error = target.open(root, candidate, false))
            return finish_target(Stage::profile, error);
        if (auto error = target.target_lock(false))
            return finish_target(Stage::profile, error);
        auto opened = data::detail::open(target.path, true);
        if (auto* error = std::get_if<int>(&opened))
            return finish_target(Stage::profile, 0, *error);
        auto db = std::get<sqlite::Database>(std::move(opened));
        auto guard = fence::detail::guard_state(db.get());
        int code = SQLITE_OK;
        if (auto* error = std::get_if<int>(&guard))
            code = *error;
        else if (std::get<std::optional<bool>>(guard) != true)
            code = SQLITE_CONSTRAINT;
        if (code == SQLITE_OK)
            code = profile(db.get(), job->value["profile"]);
        if (code == SQLITE_OK && action == Action::copied) {
            auto snapshot_cursor = data::detail::cursor(db.get());
            if (auto* error = std::get_if<int>(&snapshot_cursor))
                code = *error;
            else if (std::get<std::uint64_t>(snapshot_cursor) != job->cursor)
                code = SQLITE_CONSTRAINT;
        }
        if (auto error = generation::detail::close(db); error && code == SQLITE_OK)
            code = error;
        if (code != SQLITE_OK)
            return finish_target(Stage::profile, 0, code);
        if (action == Action::verify) {
            result.source = data::run(root, static_cast<unsigned>(data::Operation::digest), source,
                                      {}, 0, stamp);
            if (!data_ok(*result.source, false) || result.source->cursor != job->cursor)
                return finish_target(Stage::source_proof);
            result.candidate = data::run(root, static_cast<unsigned>(data::Operation::digest),
                                         candidate, {}, 0, stamp);
            if (!data_ok(*result.candidate, false) ||
                result.source->digest != result.candidate->digest || result.source->digest.empty())
                return finish_target(Stage::candidate_proof);
        }
        result.settlement = transaction(root, true, [&](sqlite3* catalogue) -> Result {
            auto value = admit(catalogue, action, id, source, candidate, job->original);
            if (auto* error = std::get_if<RecoveryFault>(&value))
                return *error;
            auto exact = std::get<Job>(std::move(value));
            if (action == Action::copied)
                return settle_phase(catalogue, std::move(exact), Event::Copied,
                                    {true, false, false, false, false}, {}, stamp);
            bool frozen = false;
            auto observed_marker =
                exists(catalogue,
                       "SELECT 1 FROM memory_settings WHERE key='frozen_generation' AND value=?1",
                       source, frozen);
            if (observed_marker != SQLITE_OK || !frozen)
                return fault(swap::Stage::guard,
                             observed_marker == SQLITE_OK ? SQLITE_CONSTRAINT : observed_marker);
            auto cursor = swap::detail::source_cursor(root, source);
            if (auto* error = std::get_if<int>(&cursor))
                return fault(swap::Stage::guard, *error);
            if (std::get<std::uint64_t>(cursor) != exact.cursor)
                return fault(swap::Stage::guard, SQLITE_CONSTRAINT);
            return settle_phase(catalogue, std::move(exact), Event::Verified,
                                {true, true, true, false, false}, result.source->digest, stamp);
        });
        if (!ok(result.settlement, true))
            return finish_target(Stage::settlement);
        result.job = result.settlement.jobs.front();
        return finish_target(Stage::complete);
    }
    if (!ok(result.settlement, true))
        return fail(Stage::settlement);
    result.job = result.settlement.jobs.front();
    return result;
}
}
