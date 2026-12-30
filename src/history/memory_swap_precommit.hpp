#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
template <class Fn, class... Input>
inline swap::Receipt transaction(std::string root, bool writing, Fn fn, Input... input) {
    struct Transaction {
        bool writing;
        swap::Receipt receipt{};
        metadata::detail::Connection connection{};
        bool committing = false;
        swap::Receipt finish(swap::Stage stage, int code) {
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
                if (auto error = generation::detail::close(&connection.db);
                    error && !receipt.cleanup)
                    receipt.cleanup = error;
            }
            for (auto* fd : {&connection.directory, &connection.root})
                if (auto error = fd->close(); error && !receipt.cleanup)
                    receipt.cleanup = error;
            if (receipt.cleanup && stage == swap::Stage::complete)
                receipt.stage = swap::Stage::cleanup;
            return std::exchange(receipt, {});
        }
        swap::Receipt execute(std::string root, Fn work, Input... payload) {
            if (!connection.open(root, writing))
                return finish(swap::Stage::open, connection.code);
            auto db = connection.db.get();
            auto code = exec(db, writing ? "BEGIN IMMEDIATE" : "BEGIN");
            if (code != SQLITE_OK)
                return finish(swap::Stage::begin, code);
            if (writing) {
                if (code = sqlite3_busy_timeout(db, 0); code != SQLITE_OK)
                    return finish(swap::Stage::begin, code);
            }
            auto value = work(db, transfer::move(payload)...);
            if (auto* error = std::get_if<RecoveryFault>(&value))
                return finish(error->stage, error->sqlite);
            receipt.jobs.push_back(std::get<Job>(transfer::move(value)).original);
            if (writing) {
                committing = true;
                if (code = exec(db, "COMMIT"); code != SQLITE_OK)
                    return finish(swap::Stage::commit, code);
                receipt.extent = swap::Extent::committed;
            }
            return finish(swap::Stage::complete, 0);
        }
    };
    return Transaction{writing}.execute(transfer::move(root), transfer::move(fn),
                                        transfer::move(input)...);
}
inline bool ok(swap::Receipt const* value, bool writing) noexcept {
    return value->stage == swap::Stage::complete && !value->system && !value->sqlite &&
           !value->cleanup && value->jobs.size() == 1 &&
           value->extent == (writing ? swap::Extent::committed : swap::Extent::not_applied);
}
inline std::optional<Job> observed(swap::Receipt const* receipt) {
    if (receipt->jobs.size() != 1)
        return {};
    auto job = swap::detail::decode_job(receipt->jobs[0]);
    if (job)
        job->original.assign(receipt->jobs[0]);
    return job;
}
inline Result admit(sqlite3* db, Action action, std::string id, std::string source,
                    std::string candidate, std::string expected) {
    auto loaded = read_job(db, transfer::move(id), true);
    if (auto* error = std::get_if<int>(&loaded))
        return fault(swap::Stage::read, *error);
    auto job = std::get<std::optional<Job>>(transfer::move(loaded));
    if (!job)
        return fault(swap::Stage::read, SQLITE_NOTFOUND);
    if (!expected.empty() && job->original != expected)
        return fault(swap::Stage::stale, SQLITE_CONSTRAINT);
    if (auto code = canonical_job(db, &*job); code != SQLITE_OK)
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
    auto selected = std::get<std::optional<metadata::detail::Binding>>(transfer::move(binding));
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
    return *transfer::move(job);
}
inline Result readback(sqlite3* db, Job job) {
    auto loaded = read_job(db, job.id, true);
    if (auto* error = std::get_if<int>(&loaded))
        return fault(swap::Stage::read, *error);
    auto row = std::get<std::optional<Job>>(transfer::move(loaded));
    if (!row || row->value != job.value)
        return fault(swap::Stage::read, SQLITE_CORRUPT);
    return *transfer::move(row);
}
inline Result reserve(sqlite3* db, Job job, std::string candidate, std::string stamp) {
    swap::Facts facts{true, false, false, false, false};
    auto prepared = job.phase == State::Preparing
                        ? std::optional<State>(job.phase)
                        : swap::transition(job.phase, Event::Retry, facts);
    auto phase = prepared ? swap::transition(*prepared, Event::Snapshot, facts) : std::nullopt;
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
    wire_json::put(&job.value, "phase", swap::spelling(*phase));
    wire_json::put(&job.value, "candidate_generation", candidate);
    wire_json::put(&job.value, "cursor", 0);
    wire_json::put(&job.value, "verified_digest", "");
    wire_json::put(&job.value, "source_digest", "");
    wire_json::put(&job.value, "indexes_ready", false);
    wire_json::put(&job.value, "error", "");
    return readback(db, transfer::move(job));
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
    wire_json::put(&job.value, "cursor", cursor);
    return readback(db, transfer::move(job));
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
        wire_json::put(&job.value, "source_digest", digest);
        wire_json::put(&job.value, "verified_digest", digest);
    } else
        code = execute(
            db,
            "UPDATE memory_swap_jobs SET phase=?1,state_json=json_set(state_json,'$.phase',?1,'$.error',''),updated_at=?2 WHERE job_id=?3",
            {swap::spelling(*phase), stamp, job.id});
    if (code != SQLITE_OK)
        return fault(swap::Stage::write, code);
    wire_json::put(&job.value, "phase", swap::spelling(*phase));
    wire_json::put(&job.value, "error", "");
    return readback(db, transfer::move(job));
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
inline bool data_ok(data::Receipt const* value, bool writing) noexcept {
    return value->stage == data::Stage::complete && !value->system && !value->sqlite &&
           !value->crypto && !value->cleanup &&
           value->candidate == (writing ? data::Extent::committed : data::Extent::not_applied) &&
           value->catalogue == data::Extent::not_applied;
}
inline int profile(sqlite3* db, Json expected) {
    auto prepared = metadata::detail::statement(
        db, "SELECT profile_json FROM memory_embedding_space WHERE singleton=1");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto code = sqlite3_step(stmt.get());
    if (code != SQLITE_ROW)
        return code == SQLITE_DONE ? SQLITE_NOTFOUND : code;
    auto raw = sqlite::column_text(stmt.get(), 0);
    if (!raw.valid || !raw.value)
        return SQLITE_CORRUPT;
    if (code = metadata::detail::done(stmt.get()); code != SQLITE_OK)
        return code;
    auto actual = metadata::detail::parse_profile(db, std::exchange(*raw.value, {})),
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
    std::optional<lease::access::shared_access<active_fence::Owner const>> fence_access,
    std::string expected) {
    using namespace detail;
    struct Progress {
        data::detail::Files target;
        int cleanup = 0;
        std::optional<swap::Receipt> admission, settlement;
        std::optional<data::Receipt> effect, source, candidate;
        std::string job;
        Receipt finish(Stage stage, int system, int code) {
            if (auto error = target.close()) {
                cleanup = error;
                if (stage == Stage::complete)
                    stage = Stage::cleanup;
            }
            return {stage,
                    system,
                    code,
                    cleanup,
                    std::exchange(admission, {}).value_or(swap::Receipt{}),
                    std::exchange(settlement, {}).value_or(swap::Receipt{}),
                    std::exchange(effect, {}),
                    std::exchange(source, {}),
                    std::exchange(candidate, {}),
                    std::exchange(job, {})};
        }
        Receipt finish(Stage stage) {
            return finish(transfer::move(stage), 0, 0);
        }

    } result;
    if (static_cast<unsigned>(action) > static_cast<unsigned>(Action::verify) || root.empty() ||
        !text(root) || !identifier(id) || !identifier(source) || stamp.empty() || !text(stamp) ||
        (action == Action::capture ? !candidate.empty()
                                   : (!identifier(candidate) || candidate == source)))
        return result.finish(Stage::input);
    if (action == Action::verify && (!fence_access || !(*fence_access)->owns(root, source)))
        return result.finish(Stage::fence);
    if (action == Action::capture) {
        auto identity = candidate_id();
        if (!identity)
            return result.finish(Stage::entropy);
        result.admission.emplace(transaction(
            root, true, [action, id, source, expected, identity, stamp](sqlite3* db) -> Result {
                auto value = admit(db, action, id, source, {}, expected);
                if (auto* error = std::get_if<RecoveryFault>(&value))
                    return *error;
                return reserve(db, std::get<Job>(transfer::move(value)), *identity, stamp);
            }));
        if (!ok(&*result.admission, true))
            return result.finish(Stage::admission);
    } else {
        result.admission.emplace(
            transaction(root, false, [action, id, source, candidate, expected](sqlite3* db) {
                return admit(db, action, id, source, candidate, expected);
            }));
        if (!ok(&*result.admission, false))
            return result.finish(Stage::admission);
    }
    auto job = observed(&*result.admission);
    if (!job)
        return result.finish(Stage::admission);
    candidate.assign(job->candidate);
    if (action == Action::capture || action == Action::replay) {
        auto physical =
            action == Action::capture ? data::Operation::snapshot : data::Operation::replay;
        result.effect.emplace(data::run(root, static_cast<unsigned>(physical), source, candidate,
                                        job->cursor, stamp));
        if (!data_ok(&*result.effect, true) ||
            (action == Action::capture && !result.effect->created))
            return result.finish(action == Action::capture ? Stage::snapshot : Stage::replay);
        result.settlement.emplace(transaction(
            root, true,
            [action, id, source, candidate, previous = job->original,
             cursor = result.effect->cursor, stamp](sqlite3* db) -> Result {
                auto value = admit(db, action, id, source, candidate, previous);
                if (auto* error = std::get_if<RecoveryFault>(&value))
                    return *error;
                return settle_cursor(db, std::get<Job>(transfer::move(value)), cursor, stamp);
            }));
    } else {
        // An actual target writer lease covers the provider profile check and
        // the subsequent exact durable phase settlement.
        if (auto error = result.target.open(root, candidate, false))
            return result.finish(Stage::profile, error, 0);
        if (auto error = result.target.target_lock(false))
            return result.finish(Stage::profile, error, 0);
        auto opened = data::detail::open(result.target.path, true);
        if (auto* error = std::get_if<int>(&opened))
            return result.finish(Stage::profile, 0, *error);
        auto db = std::get<sqlite::Database>(transfer::move(opened));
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
        if (auto error = generation::detail::close(&db); error && code == SQLITE_OK)
            code = error;
        if (code != SQLITE_OK)
            return result.finish(Stage::profile, 0, code);
        if (action == Action::verify) {
            result.source.emplace(data::run(root, static_cast<unsigned>(data::Operation::digest),
                                            source, {}, 0, stamp));
            if (!data_ok(&*result.source, false) || result.source->cursor != job->cursor)
                return result.finish(Stage::source_proof);
            result.candidate.emplace(data::run(root, static_cast<unsigned>(data::Operation::digest),
                                               candidate, {}, 0, stamp));
            if (!data_ok(&*result.candidate, false) ||
                result.source->digest != result.candidate->digest || result.source->digest.empty())
                return result.finish(Stage::candidate_proof);
        }
        result.settlement.emplace(transaction(
            root, true,
            [action, id, source, candidate, previous = job->original, root, stamp,
             digest = result.source ? result.source->digest
                                    : std::string{}](sqlite3* catalogue) -> Result {
                auto value = admit(catalogue, action, id, source, candidate, previous);
                if (auto* error = std::get_if<RecoveryFault>(&value))
                    return *error;
                auto exact = std::get<Job>(transfer::move(value));
                if (action == Action::copied)
                    return settle_phase(catalogue, transfer::move(exact), Event::Copied,
                                        {true, false, false, false, false}, {}, stamp);
                bool frozen = false;
                auto observed_marker = exists(
                    catalogue,
                    "SELECT 1 FROM memory_settings WHERE key='frozen_generation' AND value=?1",
                    source, &frozen);
                if (observed_marker != SQLITE_OK || !frozen)
                    return fault(swap::Stage::guard, observed_marker == SQLITE_OK
                                                         ? SQLITE_CONSTRAINT
                                                         : observed_marker);
                auto cursor = swap::detail::source_cursor(root, source);
                if (auto* error = std::get_if<int>(&cursor))
                    return fault(swap::Stage::guard, *error);
                if (std::get<std::uint64_t>(cursor) != exact.cursor)
                    return fault(swap::Stage::guard, SQLITE_CONSTRAINT);
                return settle_phase(catalogue, transfer::move(exact), Event::Verified,
                                    {true, true, true, false, false}, digest, stamp);
            }));
        if (!ok(&*result.settlement, true))
            return result.finish(Stage::settlement);
        result.job.assign(result.settlement->jobs.front());
        return result.finish(Stage::complete);
    }
    if (!ok(&*result.settlement, true))
        return result.finish(Stage::settlement);
    result.job.assign(result.settlement->jobs.front());
    return result.finish(Stage::complete);
}
inline Receipt run(std::string root, Action action, std::string id, std::string source,
                   std::string candidate, std::string stamp) {
    return run(transfer::move(root), transfer::move(action), transfer::move(id),
               transfer::move(source), transfer::move(candidate), transfer::move(stamp), {}, {});
}

inline Receipt
run(std::string root, Action action, std::string id, std::string source, std::string candidate,
    std::string stamp,
    std::optional<lease::access::shared_access<active_fence::Owner const>> fence_access) {
    return run(transfer::move(root), transfer::move(action), transfer::move(id),
               transfer::move(source), transfer::move(candidate), transfer::move(stamp),
               transfer::move(fence_access), {});
}

}
