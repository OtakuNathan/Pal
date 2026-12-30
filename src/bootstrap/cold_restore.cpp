#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "cold_restore.hpp"
#include "checkpoint.hpp"
#include "../persistence/values.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <algorithm>
#include "pal_native/read_range.hpp"
#include <array>
#include <openssl/rand.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native cold restore composition must compile without exceptions
#endif

namespace pal::native_v1::bootstrap {
bool RetiredArtifactEvidence::covers(std::vector<std::string> const* required) const noexcept {
    return required->empty() ||
           (code == RetiredArtifactReadCode::observed &&
            read_range::all(required->begin(), required->end(), [this](auto const* id) {
                return std::ranges::binary_search(ids, *id);
            }));
}
namespace {
// This is a cold, read-only observation under the same exclusive package
// lease held continuously by the passive Human host. The graph has no
// Artifact writer and cannot admit a new artifact reference. A terminal
// legacy record has no handler left to release. Read only the referenced
// IDs, never the asset paths. A missing, malformed or still-owned record
// confers no proof. No asset access or persistent row mutation is involved.
RetiredArtifactEvidence observe_retired_artifacts(PassiveArtifactDatabase source,
                                                  std::vector<std::string> ids) {
    if (ids.empty())
        return {RetiredArtifactReadCode::observed};
    sqlite3* raw = nullptr;
    int code =
        sqlite3_open_v2(source.path.c_str(), &raw,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database database(raw);
    auto failure = [](RetiredArtifactReadCode kind, int detail) {
        return RetiredArtifactEvidence{kind, detail};
    };
    if (code != SQLITE_OK)
        return failure(RetiredArtifactReadCode::storage, code);
    if (code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return failure(RetiredArtifactReadCode::storage, code);
    // The schema, not a user-supplied descriptor status, is the authority.
    // JSON shape matches the completed tombstone written by ArtifactManager.
    // CASE prevents JSON evaluation against a malformed blob.
    constexpr auto sql = R"sql(
SELECT artifact_id FROM artifact_records AS a
WHERE a.artifact_id COLLATE BINARY=?1 AND a.scope_key COLLATE BINARY='pal:resident' AND a.status COLLATE BINARY='retired'
  AND (SELECT count(*) FROM artifact_records AS other WHERE other.artifact_id COLLATE BINARY=?1)=1
  AND (SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN ('artifact_records','artifact_representations','artifact_hot_states'))=3
  AND a.original_path='' AND a.normalized_path=''
  AND typeof(a.original_size_bytes)='integer' AND a.original_size_bytes=0
  AND typeof(a.normalized_size_bytes)='integer' AND a.normalized_size_bytes=0
  AND NOT EXISTS(SELECT 1 FROM artifact_representations AS r WHERE r.artifact_id=a.artifact_id)
  AND NOT EXISTS(SELECT 1 FROM artifact_hot_states AS h WHERE h.artifact_id=a.artifact_id)
  AND CASE WHEN json_valid(a.metadata_blob) THEN
      json_type(a.metadata_blob)='object'
      AND (SELECT count(*) FROM json_each(a.metadata_blob))=3
      AND json_extract(a.metadata_blob,'$.managed_cleanup')='complete'
      AND json_type(a.metadata_blob,'$.retired_at')='text'
      AND length(json_extract(a.metadata_blob,'$.retired_at'))>0
      AND json_type(a.metadata_blob,'$.retirement_reason')='text'
      AND length(json_extract(a.metadata_blob,'$.retirement_reason'))>0
      ELSE 0 END
)sql";
    sqlite3_stmt* prepared = nullptr;
    code = sqlite3_prepare_v2(raw, sql, -1, &prepared, nullptr);
    sqlite::Statement statement(prepared);
    if (code != SQLITE_OK)
        return failure(RetiredArtifactReadCode::schema, code);
    RetiredArtifactEvidence result{RetiredArtifactReadCode::observed};
    std::ranges::sort(ids);
    for (auto id = ids.cbegin(); id != ids.cend(); ++id) {
        if (code = sqlite::bind_text(prepared, 1, *id); code != SQLITE_OK)
            return failure(RetiredArtifactReadCode::storage, code);
        code = sqlite3_step(prepared);
        if (code == SQLITE_ROW) {
            auto row = sqlite::column_text(prepared, 0);
            if (!row.valid || !row.value || *row.value != *id)
                return failure(RetiredArtifactReadCode::schema, SQLITE_MISMATCH);
            code = sqlite3_step(prepared);
            if (code == SQLITE_ROW)
                return failure(RetiredArtifactReadCode::schema, SQLITE_CONSTRAINT);
            if (code == SQLITE_DONE)
                result.ids.push_back(*id);
        }
        if (code != SQLITE_DONE)
            return failure(RetiredArtifactReadCode::storage, code);
        if (code = sqlite3_reset(prepared); code != SQLITE_OK)
            return failure(RetiredArtifactReadCode::storage, code);
    }
    if (code = sqlite3_finalize(statement.release()); code != SQLITE_OK)
        return failure(RetiredArtifactReadCode::storage, code);
    if (code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr); code != SQLITE_OK)
        return failure(RetiredArtifactReadCode::storage, code);
    if (code = sqlite3_close(database.release()); code != SQLITE_OK) {
        sqlite3_close_v2(raw);
        return failure(RetiredArtifactReadCode::storage, code);
    }
    return result;
}

using namespace history;
using namespace persistence;
// Only known passive predecessor module sets and readable Memory
// schemas may undergo cold reconciliation, after exact authentication.
// The desired live roster was already selected by the bootstrap, never
// inferred from stored data. Other manifests use exact admission.
struct RosterAdmission {
    manifest::Query query;
    std::optional<manifest::Receipt> introduced{};
};
using RosterChoice = std::variant<RosterAdmission, manifest::Receipt>;
RosterChoice roster_admission(manifest::Query query, ColdRosterUpgrade upgrade,
                              std::string stored_digest) {
    if (upgrade == ColdRosterUpgrade::none)
        return RosterAdmission{transfer::move(query)};
    const auto full = installed_passive_roster();
    const auto core = declared_passive_roster(false);
    const bool supported =
        (upgrade == ColdRosterUpgrade::passive_execution_v2 && query.current == full) ||
        (upgrade == ColdRosterUpgrade::declared_passive_v2 &&
         (query.current == full || query.current == core));
    if (!supported || query.host != "pal:resident" || query.mode != manifest::Mode::compile ||
        !query.stored.empty() || !query.stored_digest.empty())
        return manifest::Receipt{manifest::Code::invalid_descriptor};
    auto desired = manifest::plan(query);
    if (desired.code != manifest::Code::ok)
        return desired;
    // All predecessor fingerprints are built from known native schemas,
    // never selected from an arbitrary on-disk module list. The exact
    // source descriptor/payload is authenticated by the existing owner.
    for (bool checklist : {false, true}) {
        for (bool execution : {false, true}) {
            manifest::Query source{query.host, declared_passive_roster(checklist), query.mode,
                                   query.stored_digest, query.stored};
            if (!execution)
                source.current.pop_back();
            for (auto schema = source.current.front().readable.cbegin();
                 schema != source.current.front().readable.cend(); ++schema) {
                auto predecessor = source;
                predecessor.current.front().schema.assign(*schema);
                auto previous = manifest::plan(transfer::move(predecessor));
                if (previous.code != manifest::Code::ok)
                    return previous;
                if (stored_digest != previous.digest)
                    continue;
                if (source.current == query.current)
                    return RosterAdmission{transfer::move(query)};
                return RosterAdmission{transfer::move(source), transfer::move(desired)};
            }
        }
    }
    // Unknown fingerprints still meet the normal exact recovery gate.
    return RosterAdmission{transfer::move(query)};
}
// The authenticated predecessor has already detached History. Known
// passive additions create only empty state. Retirement may remove
// only an exactly empty Checklist record, never a real saved plan.
manifest::RecoveryCode reconcile_passive_roster(manifest::RecoveryReceipt* receipt,
                                                manifest::Receipt const* target) {
    auto decoded = decode_value(std::exchange(receipt->snapshot, {}));
    if (!decoded.failure.ok() || !decoded.value.is_object())
        return manifest::RecoveryCode::invalid_header;
    auto shell = transfer::move(decoded).value;
    auto modules = shell.find("modules");
    if (modules == shell.end() || !modules->is_object() || !modules->contains("memory") ||
        modules->size() > 3)
        return manifest::RecoveryCode::invalid_manifest;
    const bool checklist = std::ranges::find(target->order, "checklist") != target->order.end();
    if (checklist && !modules->contains("checklist"))
        modules->emplace("checklist",
                         Json{{"schema_version", "1"}, {"payload", {{"plan", nullptr}}}});
    else if (!checklist && modules->contains("checklist")) {
        auto const* prior = &(*modules)["checklist"];
        if (*prior != Json{{"schema_version", "1"}, {"payload", {{"plan", nullptr}}}}) {
            receipt->manifest.code = manifest::Code::module_set;
            receipt->manifest.module.assign("checklist");
            receipt->manifest.extra.assign(1, "checklist");
            return manifest::RecoveryCode::invalid_manifest;
        }
        modules->erase("checklist");
    }
    if (!modules->contains("execution"))
        modules->emplace("execution", Json{{"schema_version", "2"},
                                           {"payload",
                                            {{"logical_execution", {{"sessions", Json::object()}}},
                                             {"turn_contexts", Json::object()},
                                             {"result_snapshots", {{"refs", Json::array()}}}}}});
    if (modules->size() != target->order.size() ||
        read_range::any(target->order.cbegin(), target->order.cend(),
                        [modules](auto const* id) { return !modules->contains(*id); }))
        return manifest::RecoveryCode::invalid_manifest;
    wire_json::put(&shell, "runtime_spec_hash", target->digest);
    // The receipt already surrendered the old wire to decode_value.
    if (pack_snapshot(&shell, &receipt->snapshot) != persistence::Code::ok)
        return manifest::RecoveryCode::encode_failure;
    receipt->upgraded = true;
    return manifest::RecoveryCode::ok;
}
std::optional<std::string> random_identity(std::string prefix) noexcept {
    std::array<unsigned char, 6> bytes;
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
        return {};
    constexpr char hex[] = "0123456789abcdef";
    for (auto byte : bytes) {
        prefix += hex[byte >> 4];
        prefix += hex[byte & 15];
    }
    return prefix;
}
}
std::variant<std::unique_ptr<ColdMemory>, ColdRestoreCode> empty_memory() noexcept {
    auto incarnation = random_identity("inc-");
    auto cut_id = random_identity("cut-");
    if (!incarnation || !cut_id)
        return ColdRestoreCode::cut_identity;
    return std::make_unique<ColdMemory>(
        std::make_unique<history::TurnTable>(history::TableNumber{},
                                             history::HistoricalArtifactProjection::unavailable),
        std::make_unique<persistence::memory_metadata::Owner>(),
        std::make_unique<history::CutAuthority>(
            history::OwnerStamp{*transfer::move(incarnation), *transfer::move(cut_id)}));
}
PrefixPromotion promote_closed_prefix(ColdMemory* memory) noexcept {
    using namespace history;
    if (!memory->records || !memory->cut)
        return {{TableCode::invalid, "missing native history owner"}};
    auto current = memory->cut->read();
    if (current.status != Status::ok || !current.stamp)
        return {{}, current.status == Status::ok ? Status::invalid : current.status};
    auto const* prior = &*current.stamp;
    SubmissionPosition start{prior->whole, prior->intra};
    auto target = memory->records->promotable(start, false);
    if (!target.outcome)
        return {target.outcome};
    if (target.position == start)
        return {};
    if (prior->revision == std::numeric_limits<std::uint64_t>::max())
        return {{}, Status::exhausted};
    auto identity = random_identity("cut-");
    if (!identity)
        return {{}, Status::invalid};
    auto next = OwnerStamp{prior->incarnation,    *transfer::move(identity), target.position.whole,
                           target.position.intra, prior->revision + 1,       prior->generation};
    auto prepared = memory->cut->prepare(Change::promote, prior, transfer::move(next));
    if (prepared.status != Status::ok)
        return {{}, prepared.status};
    auto published = memory->cut->publish(prepared.ticket);
    if (published.status != Status::ok)
        return {{}, published.status, memory->cut->abort(prepared.ticket)};
    return {{}, Status::ok, {}, true};
}
namespace {
using namespace history;
using namespace persistence;
auto fail_history(ColdRestoreResult partial, TableOutcome error, ColdRestoreCode code)
    -> ColdRestoreResult {
    return {code,
            partial.sequence,
            partial.journal_failure,
            partial.manifest_failure,
            transfer::move(partial).manifest,
            memory_metadata::Code::ok,
            {},
            error};
}
// The detached table is owned throughout recovery. On refusal it and all
// other graph components are destroyed without publishing a replacement.
struct DetachedRecovery {
    std::unique_ptr<TurnTable> records =
        std::make_unique<TurnTable>(TableNumber{}, HistoricalArtifactProjection::unavailable);
    auto restore(std::unique_ptr<memory_metadata::Owner> metadata_owner,
                 cold_record::RecoveryReferences references, ColdRestoreInput input,
                 manifest::RecoveryReceipt admitted, ColdRestoreResult result)
        -> ColdRestoreResult {
        bool had_root = !admitted.history_root.empty();
        auto history = prepare_detached_checkpoint_packed(
            records.get(), std::exchange(admitted.history, {}),
            std::exchange(input.repair_root, {}), std::exchange(admitted.history_root, {}));
        if (!history.records.outcome)
            return fail_history(transfer::move(result), history.records.outcome,
                                ColdRestoreCode::history);
        if (history.records.tokens.size() != admitted.history_count ||
            bool(history.stamp) != had_root ||
            bool(history.records.summary) != !history.records.summary_turn.empty())
            return fail_history(transfer::move(result),
                                {TableCode::invalid, "incomplete cold history receipt"},
                                ColdRestoreCode::history);
        // Publication into the detached table does not change the live graph.
        auto published = records->publish(history.records.ticket);
        if (!published)
            return fail_history(transfer::move(result), published, ColdRestoreCode::history);
        std::optional<RetiredArtifactEvidence> retired;
        if (input.passive_artifacts) {
            auto artifacts = records->compact_references<ir::ArtifactRef>();
            if (!artifacts.outcome)
                return fail_history(transfer::move(result), artifacts.outcome,
                                    ColdRestoreCode::history);
            retired.emplace(observe_retired_artifacts(*transfer::move(input).passive_artifacts,
                                                      transfer::move(artifacts).ids));
        }
        std::optional<std::unique_ptr<CutAuthority>> authority;
        if (history.stamp) {
            authority.emplace(
                std::make_unique<CutAuthority>(*std::exchange(history.stamp, std::nullopt)));
        } else {
            // Explicit old-payload migration: derive the closed prefix from the
            // restored physical table. Use the existing generated promotion relation.
            result.code = ColdRestoreCode::cut_identity;
            auto incarnation = random_identity("inc-");
            auto cut_id = random_identity("cut-");
            if (!incarnation || !cut_id)
                return result;
            OwnerStamp initial{*transfer::move(incarnation), *transfer::move(cut_id)};
            authority.emplace(std::make_unique<CutAuthority>(initial));
            auto position = records->promotable({}, false);
            if (!position.outcome)
                return fail_history(transfer::move(result), position.outcome,
                                    ColdRestoreCode::history);
            if (position.position != SubmissionPosition{}) {
                auto promoted_id = random_identity("cut-");
                if (!promoted_id)
                    return result;
                result.code = ColdRestoreCode::cut;
                auto next = OwnerStamp{initial.incarnation,
                                       *transfer::move(promoted_id),
                                       position.position.whole,
                                       position.position.intra,
                                       1,
                                       0};
                auto prepared =
                    (*authority)->prepare(Change::promote, &initial, transfer::move(next));
                result.cut_failure = prepared.status;
                if (prepared.status != Status::ok)
                    return result;
                result.cut_failure = (*authority)->publish(prepared.ticket).status;
                if (result.cut_failure != Status::ok)
                    return result;
            }
        }
        result.code = ColdRestoreCode::cut;
        auto cut = (*authority)->read();
        result.cut_failure = cut.status;
        if (cut.status != Status::ok || !cut.stamp)
            return result;

        auto memory = std::make_unique<ColdMemory>(
            std::exchange(records, {}), transfer::move(metadata_owner), *transfer::move(authority),
            transfer::move(references), std::exchange(history.records.conversation_turns, {}),
            transfer::move(retired).value_or(RetiredArtifactEvidence{}));
        return {ColdRestoreCode::prepared,
                result.sequence,
                result.journal_failure,
                result.manifest_failure,
                transfer::move(result).manifest,
                memory_metadata::Code::ok,
                {},
                {},
                cut.status,
                admitted.upgraded,
                had_root,
                transfer::move(admitted).snapshot,
                transfer::move(memory)};
    }
};
}
ColdRestoreResult prepare_cold_restore(persistence::Reply journal,
                                       ColdRestoreInput input) noexcept {
    using namespace history;
    using namespace persistence;
    if (!journal.failure.ok())
        return {ColdRestoreCode::journal, journal.sequence, journal.failure};
    manifest::Owner manifest_owner(1);
    if (!journal.sequence) {
        auto compiled = manifest_owner.query(input.descriptors);
        bool valid = input.descriptors.mode == manifest::Mode::compile &&
                     compiled.code == manifest::Code::ok;
        return {valid ? ColdRestoreCode::absent : ColdRestoreCode::manifest, 0, journal.failure,
                valid ? manifest::RecoveryCode::ok : manifest::RecoveryCode::invalid_manifest,
                transfer::move(compiled)};
    }
    auto choice = roster_admission(std::exchange(input.descriptors, {}), input.roster_upgrade,
                                   journal.runtime_spec_hash);
    if (std::holds_alternative<manifest::Receipt>(choice))
        return {ColdRestoreCode::manifest, journal.sequence, journal.failure,
                manifest::RecoveryCode::invalid_manifest,
                std::get<manifest::Receipt>(transfer::move(choice))};
    auto selected = std::get<RosterAdmission>(transfer::move(choice));
    auto admitted = manifest_owner.admit_recovery(
        {std::exchange(selected.query, {}), journal.sequence,
         std::exchange(journal.runtime_spec_hash, {}), std::exchange(journal.snapshot, {}), true});
    if (admitted.code == manifest::RecoveryCode::ok && selected.introduced)
        admitted.code = reconcile_passive_roster(&admitted, &*selected.introduced);
    ColdRestoreResult result{ColdRestoreCode::manifest, journal.sequence, journal.failure,
                             admitted.code,
                             (admitted.code == manifest::RecoveryCode::ok && selected.introduced)
                                 ? *transfer::move(selected).introduced
                                 : std::exchange(admitted.manifest, {})};
    if (admitted.code != manifest::RecoveryCode::ok)
        return result;
    auto metadata_owner = std::make_unique<memory_metadata::Owner>();
    auto metadata = metadata_owner->restore({std::exchange(admitted.memory_metadata, {}),
                                             memory_metadata::Projection::detached_retired});
    result.metadata_failure = metadata.code;
    if (metadata.code != memory_metadata::Code::ok) {
        result.metadata_field.assign(transfer::move(metadata).field);
        result.code = ColdRestoreCode::memory_metadata;
        return result;
    }
    auto references = read_packed_recovery_references(admitted.history, true);
    if (!references.outcome || references.count != admitted.history_count)
        return fail_history(transfer::move(result),
                            references.outcome
                                ? TableOutcome{TableCode::invalid, "cold reference count mismatch"}
                                : references.outcome,
                            ColdRestoreCode::reference_inventory);
    // Do not discard legacy metadata or silently coerce it differently from
    // the explicit portable migration contract.
    if (references.legacy) {
        result.code = ColdRestoreCode::legacy_reference;
        return result;
    }
    for (auto shape = references.replay_shapes.cbegin(); shape != references.replay_shapes.cend();
         ++shape)
        if (std::ranges::find(input.replay_shapes, *shape) == input.replay_shapes.end()) {
            result.code = ColdRestoreCode::replay_identity;
            return result;
        }

    return DetachedRecovery{}.restore(transfer::move(metadata_owner), transfer::move(references),
                                      transfer::move(input), transfer::move(admitted),
                                      transfer::move(result));
}
ColdRestoreResult read_cold_restore(std::string runtime_root, ColdRestoreInput input) noexcept {
    return prepare_cold_restore(read_checkpoint(transfer::move(runtime_root)),
                                transfer::move(input));
}
}
