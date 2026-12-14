#include "cold_restore.hpp"
#include "checkpoint.hpp"
#include "../persistence/values.hpp"
#include "pal_native/sqlite_helpers.hpp"
#include <algorithm>
#include <array>
#include <openssl/rand.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native cold restore composition must compile without exceptions
#endif

namespace pal::native_v1::bootstrap {
bool RetiredArtifactEvidence::covers(std::vector<std::string> const& required) const noexcept {
    return required.empty() || (code == RetiredArtifactReadCode::observed &&
                                std::ranges::all_of(required, [&](auto const& id) {
                                    return std::ranges::binary_search(ids, id);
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
    if ((code = sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr)) != SQLITE_OK)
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
    for (auto const& id : ids) {
        if ((code = sqlite::bind_text(prepared, 1, id)) != SQLITE_OK)
            return failure(RetiredArtifactReadCode::storage, code);
        code = sqlite3_step(prepared);
        if (code == SQLITE_ROW) {
            auto row = sqlite::column_text(prepared, 0);
            if (!row.valid || !row.value || *row.value != id)
                return failure(RetiredArtifactReadCode::schema, SQLITE_MISMATCH);
            code = sqlite3_step(prepared);
            if (code == SQLITE_ROW)
                return failure(RetiredArtifactReadCode::schema, SQLITE_CONSTRAINT);
            if (code == SQLITE_DONE)
                result.ids.push_back(id);
        }
        if (code != SQLITE_DONE)
            return failure(RetiredArtifactReadCode::storage, code);
        if ((code = sqlite3_reset(prepared)) != SQLITE_OK)
            return failure(RetiredArtifactReadCode::storage, code);
    }
    if ((code = sqlite3_finalize(statement.release())) != SQLITE_OK)
        return failure(RetiredArtifactReadCode::storage, code);
    if ((code = sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr)) != SQLITE_OK)
        return failure(RetiredArtifactReadCode::storage, code);
    if ((code = sqlite3_close(database.release())) != SQLITE_OK) {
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
    std::optional<manifest::Receipt> introduced;
};
using RosterChoice = std::variant<RosterAdmission, manifest::Receipt>;
RosterChoice roster_admission(manifest::Query query, ColdRosterUpgrade upgrade,
                              std::string stored_digest) {
    if (upgrade == ColdRosterUpgrade::none)
        return RosterAdmission{std::move(query)};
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
            auto source = query;
            source.current = declared_passive_roster(checklist);
            if (!execution)
                source.current.pop_back();
            for (auto const& schema : source.current.front().readable) {
                auto predecessor = source;
                predecessor.current.front().schema = schema;
                auto previous = manifest::plan(std::move(predecessor));
                if (previous.code != manifest::Code::ok)
                    return previous;
                if (stored_digest != previous.digest)
                    continue;
                if (source.current == query.current)
                    return RosterAdmission{std::move(query)};
                return RosterAdmission{std::move(source), std::move(desired)};
            }
        }
    }
    // Unknown fingerprints still meet the normal exact recovery gate.
    return RosterAdmission{std::move(query)};
}
// The authenticated predecessor has already detached History. Known
// passive additions create only empty state. Retirement may remove
// only an exactly empty Checklist record, never a real saved plan.
manifest::RecoveryCode reconcile_passive_roster(manifest::RecoveryReceipt& receipt,
                                                manifest::Receipt target) {
    auto decoded = decode_value(std::move(receipt.snapshot));
    if (!decoded.failure.ok() || !decoded.value.is_object())
        return manifest::RecoveryCode::invalid_header;
    auto& shell = decoded.value;
    auto modules = shell.find("modules");
    if (modules == shell.end() || !modules->is_object() || !modules->contains("memory") ||
        modules->size() > 3)
        return manifest::RecoveryCode::invalid_manifest;
    const bool checklist = std::ranges::find(target.order, "checklist") != target.order.end();
    if (checklist && !modules->contains("checklist"))
        modules->emplace("checklist",
                         Json{{"schema_version", "1"}, {"payload", {{"plan", nullptr}}}});
    else if (!checklist && modules->contains("checklist")) {
        auto const& prior = (*modules)["checklist"];
        if (prior != Json{{"schema_version", "1"}, {"payload", {{"plan", nullptr}}}}) {
            receipt.manifest.code = manifest::Code::module_set;
            receipt.manifest.module = "checklist";
            receipt.manifest.extra = {"checklist"};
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
    if (modules->size() != target.order.size() ||
        std::ranges::any_of(target.order, [&](auto const& id) { return !modules->contains(id); }))
        return manifest::RecoveryCode::invalid_manifest;
    shell["runtime_spec_hash"] = target.digest;
    auto packed = encode_value(shell);
    if (!packed.failure.ok())
        return manifest::RecoveryCode::encode_failure;
    receipt.snapshot = std::move(packed.value);
    receipt.manifest = std::move(target);
    receipt.upgraded = true;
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
    auto value = std::make_unique<ColdMemory>();
    value->records = std::make_unique<history::TurnTable>(
        history::TableNumber{}, history::HistoricalArtifactProjection::unavailable);
    value->metadata = std::make_unique<persistence::memory_metadata::Owner>();
    value->cut = std::make_unique<history::CutAuthority>(
        history::OwnerStamp{std::move(*incarnation), std::move(*cut_id)});
    return value;
}
PrefixPromotion promote_closed_prefix(ColdMemory& memory) noexcept {
    using namespace history;
    if (!memory.records || !memory.cut)
        return {{TableCode::invalid, "missing native history owner"}};
    auto current = memory.cut->read();
    if (current.status != Status::ok || !current.stamp)
        return {{}, current.status == Status::ok ? Status::invalid : current.status};
    auto const& prior = *current.stamp;
    SubmissionPosition start{prior.whole, prior.intra};
    auto target = memory.records->promotable(start, false);
    if (!target.outcome)
        return {target.outcome};
    if (target.position == start)
        return {};
    if (prior.revision == std::numeric_limits<std::uint64_t>::max())
        return {{}, Status::exhausted};
    auto identity = random_identity("cut-");
    if (!identity)
        return {{}, Status::invalid};
    auto next = OwnerStamp{prior.incarnation,     std::move(*identity), target.position.whole,
                           target.position.intra, prior.revision + 1,   prior.generation};
    auto prepared = memory.cut->prepare(Change::promote, prior, std::move(next));
    if (prepared.status != Status::ok)
        return {{}, prepared.status};
    auto published = memory.cut->publish(prepared.ticket);
    if (published.status != Status::ok)
        return {{}, published.status, memory.cut->abort(prepared.ticket)};
    return {{}, Status::ok, {}, true};
}
ColdRestoreResult prepare_cold_restore(persistence::Reply journal,
                                       ColdRestoreInput input) noexcept {
    using namespace history;
    using namespace persistence;
    ColdRestoreResult result{ColdRestoreCode::journal};
    result.sequence = journal.sequence;
    result.journal_failure = journal.failure;
    if (!journal.failure.ok())
        return result;
    manifest::Owner manifest_owner(1);
    if (!journal.sequence) {
        result.manifest = manifest_owner.query(input.descriptors);
        if (input.descriptors.mode != manifest::Mode::compile ||
            result.manifest.code != manifest::Code::ok) {
            result.code = ColdRestoreCode::manifest;
            result.manifest_failure = manifest::RecoveryCode::invalid_manifest;
            return result;
        }
        result.code = ColdRestoreCode::absent;
        return result;
    }
    auto choice = roster_admission(std::move(input.descriptors), input.roster_upgrade,
                                   journal.runtime_spec_hash);
    result.code = ColdRestoreCode::manifest;
    if (auto* refused = std::get_if<manifest::Receipt>(&choice)) {
        result.manifest = std::move(*refused);
        result.manifest_failure = manifest::RecoveryCode::invalid_manifest;
        return result;
    }
    auto selected = std::get<RosterAdmission>(std::move(choice));
    auto admitted = manifest_owner.admit_recovery({std::move(selected.query), journal.sequence,
                                                   std::move(journal.runtime_spec_hash),
                                                   std::move(journal.snapshot), true});
    if (admitted.code == manifest::RecoveryCode::ok && selected.introduced)
        admitted.code = reconcile_passive_roster(admitted, std::move(*selected.introduced));
    result.manifest_failure = admitted.code;
    result.manifest = std::move(admitted.manifest);
    if (admitted.code != manifest::RecoveryCode::ok)
        return result;

    auto candidate = std::make_unique<ColdMemory>();
    candidate->metadata = std::make_unique<memory_metadata::Owner>();
    auto metadata = candidate->metadata->restore(
        {std::move(admitted.memory_metadata), memory_metadata::Projection::detached_retired});
    result.metadata_failure = metadata.code;
    if (metadata.code != memory_metadata::Code::ok) {
        result.metadata_field = std::move(metadata.field);
        result.code = ColdRestoreCode::memory_metadata;
        return result;
    }
    candidate->references = read_packed_recovery_references(admitted.history, true);
    auto const& references = candidate->references; // local synchronous borrow
    if (!references.outcome || references.count != admitted.history_count) {
        result.code = ColdRestoreCode::reference_inventory;
        result.history_failure =
            references.outcome ? TableOutcome{TableCode::invalid, "cold reference count mismatch"}
                               : references.outcome;
        return result;
    }
    // Do not discard legacy metadata or silently coerce it differently from
    // the explicit portable migration contract.
    if (references.legacy) {
        result.code = ColdRestoreCode::legacy_reference;
        return result;
    }
    for (auto const& shape : references.replay_shapes)
        if (std::ranges::find(input.replay_shapes, shape) == input.replay_shapes.end()) {
            result.code = ColdRestoreCode::replay_identity;
            return result;
        }

    candidate->records =
        std::make_unique<TurnTable>(TableNumber{}, HistoricalArtifactProjection::unavailable);
    bool had_root = !admitted.history_root.empty();
    auto history = prepare_detached_checkpoint_packed(
        *candidate->records, std::move(admitted.history), std::move(input.repair_root),
        std::move(admitted.history_root));
    result.history_failure = history.records.outcome;
    result.code = ColdRestoreCode::history;
    if (!history.records.outcome)
        return result;
    if (history.records.tokens.size() != admitted.history_count ||
        bool(history.stamp) != had_root ||
        bool(history.records.summary) != !history.records.summary_turn.empty()) {
        result.history_failure = {TableCode::invalid, "incomplete cold history receipt"};
        return result;
    }
    // Publishing a detached table is not publication into the live graph.
    result.history_failure = candidate->records->publish(history.records.ticket);
    if (!result.history_failure)
        return result;
    candidate->conversation_turns = std::move(history.records.conversation_turns);
    if (input.passive_artifacts) {
        auto artifacts = candidate->records->compact_references<ir::ArtifactRef>();
        if (!artifacts.outcome) {
            result.history_failure = std::move(artifacts.outcome);
            return result;
        }
        candidate->retired_artifacts = observe_retired_artifacts(
            std::move(*input.passive_artifacts), std::move(artifacts.ids));
    }

    result.code = ColdRestoreCode::cut;
    if (history.stamp) {
        candidate->cut = std::make_unique<CutAuthority>(std::move(*history.stamp));
    } else {
        // Explicit old-payload migration: derive the closed prefix from the
        // restored physical table. Use the existing generated promotion relation.
        result.code = ColdRestoreCode::cut_identity;
        auto incarnation = random_identity("inc-");
        auto cut_id = random_identity("cut-");
        if (!incarnation || !cut_id)
            return result;
        OwnerStamp initial{std::move(*incarnation), std::move(*cut_id)};
        candidate->cut = std::make_unique<CutAuthority>(initial);
        auto position = candidate->records->promotable({}, false);
        if (!position.outcome) {
            result.code = ColdRestoreCode::history;
            result.history_failure = position.outcome;
            return result;
        }
        if (position.position != SubmissionPosition{}) {
            auto promoted_id = random_identity("cut-");
            if (!promoted_id)
                return result;
            result.code = ColdRestoreCode::cut;
            auto next = OwnerStamp{initial.incarnation,
                                   std::move(*promoted_id),
                                   position.position.whole,
                                   position.position.intra,
                                   1,
                                   0};
            auto prepared = candidate->cut->prepare(Change::promote, initial, std::move(next));
            result.cut_failure = prepared.status;
            if (prepared.status != Status::ok)
                return result;
            result.cut_failure = candidate->cut->publish(prepared.ticket).status;
            if (result.cut_failure != Status::ok)
                return result;
        }
    }
    result.code = ColdRestoreCode::cut;
    auto cut = candidate->cut->read();
    result.cut_failure = cut.status;
    if (cut.status != Status::ok || !cut.stamp)
        return result;

    result.code = ColdRestoreCode::prepared;
    result.upgraded = admitted.upgraded;
    result.persisted_cut = had_root;
    result.module_shell = std::move(admitted.snapshot);
    result.memory = std::move(candidate);
    return result;
}
ColdRestoreResult read_cold_restore(std::string runtime_root, ColdRestoreInput input) noexcept {
    return prepare_cold_restore(read_checkpoint(std::move(runtime_root)), std::move(input));
}
}
