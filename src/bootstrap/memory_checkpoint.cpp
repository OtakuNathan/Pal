#include "memory_checkpoint.hpp"
#include "../persistence/lane.hpp"
#include "../history/frozen_archive.hpp"
#include <algorithm>
#include <limits>
#include <new>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native Memory checkpoint composition must compile without exceptions
#endif

namespace pal::native_v1::bootstrap {
using namespace persistence;
using namespace history;
namespace {
MemoryCheckpointAdmission storage_failure(Failure failure) noexcept {
    return {MemoryCheckpointCode::storage, failure};
}
}
namespace {
MemoryCheckpointAdmission reference_retirement(ColdMemory const& memory,
                                               std::optional<std::uint64_t> cut,
                                               std::optional<LogicalRetirementProof> const& proof,
                                               bool snapshot_custody) noexcept {
    if (!memory.records)
        return {MemoryCheckpointCode::unavailable};
    auto snapshots = memory.records->initial_snapshot_references();
    auto results = memory.records->compact_references<ir::ToolResult>();
    if (!snapshots.outcome)
        return {MemoryCheckpointCode::history, {}, snapshots.outcome};
    if (!results.outcome)
        return {MemoryCheckpointCode::history, {}, results.outcome};
    if (!results.legacy.empty() || memory.references.legacy ||
        (!snapshot_custody && (!snapshots.rows.empty() || !memory.references.references.empty())))
        return {MemoryCheckpointCode::reference_owner};
    if (snapshot_custody && std::ranges::any_of(snapshots.rows, [](auto const& row) {
            return std::holds_alternative<std::string>(row);
        }))
        return {MemoryCheckpointCode::reference_owner};
    if (proof || !results.ids.empty()) {
        auto plan = memory.records->logical_result_cut(cut);
        if (auto* failure = std::get_if<TableOutcome>(&plan))
            return {MemoryCheckpointCode::history, {}, std::move(*failure)};
        if (!proof || !proof->matches(std::get<LogicalResultCut>(plan)))
            return {MemoryCheckpointCode::reference_owner};
    }
    return {};
}
// Reset still uses passive cold-recovery evidence. Compact only rewrites
// history: it neither owns nor retires an Artifact handler.
MemoryCheckpointAdmission passive_reset_artifact_admission(ColdMemory const& memory) {
    auto artifacts = memory.records->compact_references<ir::ArtifactRef>();
    if (!artifacts.outcome)
        return {MemoryCheckpointCode::history, {}, artifacts.outcome};
    if (!artifacts.legacy.empty())
        return {MemoryCheckpointCode::reference_owner};
    if (!memory.retired_artifacts.covers(artifacts.ids)) {
        auto const& evidence = memory.retired_artifacts;
        // TableOutcome borrows its diagnostic. Keep the text static and
        // carry the SQLite result in the typed storage failure.
        if (evidence.code == RetiredArtifactReadCode::storage ||
            evidence.code == RetiredArtifactReadCode::schema)
            return {MemoryCheckpointCode::reference_owner,
                    {persistence::Code::io, evidence.sqlite_code},
                    {TableCode::unsupported, "terminal artifact proof read failed"}};
        return {MemoryCheckpointCode::reference_owner,
                {},
                {TableCode::unsupported, "missing terminal artifact retirement evidence"}};
    }
    return {};
}
}
std::variant<SnapshotCompactCut, TableOutcome> snapshot_compact_cut(ColdMemory const& memory,
                                                                    std::uint64_t whole) {
    if (!memory.records || !whole || memory.references.legacy)
        return TableOutcome{TableCode::invalid, "invalid physical compact source"};
    auto identity = memory.records->identity();
    if (!identity.outcome)
        return identity.outcome;
    auto index = memory.records->index();
    if (!index.outcome)
        return index.outcome;
    if (!identity.table || whole > index.keys.size())
        return TableOutcome{TableCode::invalid, "physical compact cut outside history"};
    std::map<std::string_view, std::pair<std::uint64_t, bool>, std::less<>> keys;
    for (std::size_t i = 0; i < index.keys.size(); ++i)
        if (!keys.emplace(index.keys[i].id, std::pair{index.keys[i].token, i >= whole}).second)
            return TableOutcome{TableCode::schema, "duplicate physical compact record"};
    auto refs = memory.records->initial_snapshot_references();
    if (!refs.outcome)
        return refs.outcome;
    SnapshotCompactCut result{whole, {identity.table}, {identity.table}};
    auto bind = [](SnapshotCustodyFacts& target, ToolReferenceValue const& row,
                   std::uint64_t token) {
        if (!token || !target.turns.emplace(row.turn_id, token).second)
            return false;
        for (auto const& ref : row.refs) {
            auto [prior, inserted] = target.references.emplace(ref.snapshot_id, ref);
            if (!inserted && !same_snapshot_content(prior->second, ref))
                return false;
        }
        return true;
    };
    for (auto const& row : refs.rows) {
        auto* pin = std::get_if<ToolReferencePin>(&row);
        if (!pin || !pin->value || pin->value->legacy || pin->value->refs.empty())
            return TableOutcome{TableCode::unsupported, "legacy physical compact reference"};
        auto key = keys.find(pin->value->turn_id);
        if (key == keys.end() || !bind(result.before, *pin->value, key->second.first) ||
            (key->second.second && !bind(result.after, *pin->value, key->second.first)))
            return TableOutcome{TableCode::schema, "inconsistent physical compact ownership"};
    }
    if (auto valid = memory.records->check_snapshot_epoch(refs.epoch); !valid)
        return valid;
    return result;
}
MemoryCheckpointAdmission
reference_retirement_admission(ColdMemory const& memory, std::optional<std::uint64_t> cut,
                               std::optional<LogicalRetirementProof> const& proof,
                               std::optional<SnapshotCompactProof> const& snapshots) noexcept {
    if (snapshots) {
        if (!cut || !proof)
            return {MemoryCheckpointCode::reference_owner};
        auto actual = snapshot_compact_cut(memory, *cut);
        if (auto* failed = std::get_if<TableOutcome>(&actual))
            return {MemoryCheckpointCode::history, {}, *failed};
        if (!snapshots->matches(std::get<SnapshotCompactCut>(actual)))
            return {MemoryCheckpointCode::reference_owner};
    }
    return reference_retirement(memory, cut, proof, snapshots.has_value());
}
MemoryCheckpoint::MemoryCheckpoint(std::string runtime_root, Key key, ColdRestoreInput descriptors)
    : restore_(std::move(descriptors)),
      archive_directory_(runtime_root + (runtime_root.ends_with('/') ? "" : "/") +
                         "data/conversation-history") {
    auto const& query = restore_.descriptors;
    // The checkpoint composes only the Memory payload itself. A graph
    // with additional modules can be restored detached, and saved only
    // with their complete explicitly supplied current contributions.
    const auto memory = std::count_if(query.current.begin(), query.current.end(),
                                      [](auto const& module) { return module.id == "memory"; });
    const auto current_memory =
        std::find_if(query.current.begin(), query.current.end(),
                     [](auto const& module) { return module.id == "memory"; });
    // This writer emits the current MemoryRuntimeState schema, not an
    // arbitrary older/readable or future module schema label.
    if (query.mode != manifest::Mode::compile || memory != 1 || current_memory->schema != "6") {
        manifest_.code = manifest::Code::invalid_descriptor;
        return;
    }
    manifest::Owner owner(1);
    manifest_ = owner.query(query);
    if (manifest_.code != manifest::Code::ok)
        return;
    lane_.reset(new (std::nothrow) Lane(std::move(runtime_root), std::move(key), false, true));
}
MemoryCheckpoint::~MemoryCheckpoint() = default;
void MemoryCheckpoint::invalidate() noexcept {
    if (round_queue_active_ && lane_)
        (void)lane_->finish_round_queue();
    round_queue_active_ = false;
    capture_cursor_.reset();
    queued_cursor_.reset();
    queued_cut_.reset();
    if (round_phase_.state() == RoundQueuePhaseMachine::State::Faulted)
        (void)round_phase_.dispatch<RoundQueuePhaseMachine::Event::Clear>();
    sequence_.reset();
    bound_table_ = 0;
    stored_spec_.clear();
    cursor_ = {};
    staged_.reset();
    durable_cut_.reset();
    restored_archive_cursor_.reset();
    reset_archive_debt_.reset();
    active_compact_debt_.reset();
}
MemoryCheckpointAdmission MemoryCheckpoint::status() const noexcept {
    if (!on_owner())
        return {MemoryCheckpointCode::wrong_owner};
    if (manifest_.code != manifest::Code::ok)
        return {MemoryCheckpointCode::manifest};
    if (!lane_)
        return {MemoryCheckpointCode::unavailable};
    auto value = lane_->status();
    if (!value.ok())
        return storage_failure(value);
    return {};
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_restore() noexcept {
    auto admitted = status();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    if (pending_)
        return {MemoryCheckpointCode::busy};
    auto receipt = lane_->submit_read(SnapshotReadView::durable);
    if (!receipt.failure.ok())
        return storage_failure(receipt.failure);
    invalidate();
    pending_.emplace(Pending{Operation::read, receipt.ticket.value, {}});
    admitted.ticket = receipt.ticket.value;
    admitted.fd = lane_->wake_fd();
    return admitted;
}
MemoryRestoreJoin MemoryCheckpoint::take_restore(std::uint64_t ticket) noexcept {
    if (!on_owner() || !lane_)
        return {{Code::unavailable}};
    if (!pending_ || pending_->operation != Operation::read || pending_->ticket != ticket)
        return {{Code::stale}};
    auto value = lane_->take({ticket});
    if (!value.ready)
        return {value.transport};
    pending_.reset();
    auto sequence = value.reply.sequence;
    auto spec = value.reply.runtime_spec_hash;
    auto restored = prepare_cold_restore(std::move(value.reply), restore_);
    if (restored.code == ColdRestoreCode::prepared) {
        auto identity = restored.memory && restored.memory->records
                            ? restored.memory->records->identity()
                            : TableIdentity{{TableCode::invalid, "missing restored history owner"}};
        if (!identity.outcome || !identity.table) {
            restored.code = ColdRestoreCode::history;
            restored.history_failure = identity.outcome;
            restored.memory.reset();
            restored.module_shell.clear();
        } else if (value.transport.ok()) {
            bound_table_ = identity.table;
            // The new native archive effect may not consume a synthesized
            // legacy cut or unpersisted upgraded snapshot.
            if (restored.persisted_cut && !restored.upgraded && spec == manifest_.digest &&
                restored.memory->cut) {
                auto cut = restored.memory->cut->read();
                auto keys = restored.memory->records->index();
                if (cut.status == Status::ok && cut.stamp && keys.outcome) {
                    durable_cut_ = std::move(cut.stamp);
                    restored_archive_cursor_.emplace(
                        CheckpointCursor{identity.table, std::move(keys.keys)});
                }
            }
        }
    }
    if (value.transport.ok() &&
        (restored.code == ColdRestoreCode::prepared || restored.code == ColdRestoreCode::absent)) {
        sequence_ = sequence;
        stored_spec_ = std::move(spec);
    }
    return {value.transport, true, std::move(restored)};
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_save(ColdMemory& memory, std::string stage,
                                                       bool rebase) noexcept {
    return begin_save(memory, std::move(stage), std::vector<ModuleContribution>{}, rebase);
}
MemoryCheckpointAdmission MemoryCheckpoint::save_admission() const noexcept {
    auto admitted = status();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    if (pending_)
        return {MemoryCheckpointCode::busy};
    if (reset_archive_debt_ || active_compact_debt_)
        return {MemoryCheckpointCode::archive};
    if (!sequence_)
        return {MemoryCheckpointCode::unobserved};
    if (*sequence_ == std::numeric_limits<std::uint64_t>::max())
        return {MemoryCheckpointCode::overflow};
    return admitted;
}
std::variant<MemoryCheckpoint::PreparedModules, MemoryCheckpointAdmission>
MemoryCheckpoint::prepare_modules(std::vector<ModuleContribution> contributions,
                                  bool validate_payloads) const noexcept {
    // Validate only the declared module inventory/schema here. Payload
    // decoding and aggregate packed bounds remain with the journal lane.
    // Neither owner-local failure nor omitted state produces a submission.
    const auto& descriptors = restore_.descriptors.current;
    auto refuse = [](manifest::Code code, std::string module, Failure storage = {}) {
        MemoryCheckpointAdmission result{MemoryCheckpointCode::manifest};
        result.storage = storage;
        result.contribution_failure.emplace(MemoryContributionFailure{code, std::move(module)});
        return result;
    };
    std::vector<std::string> seen;
    std::size_t total = 0;
    seen.reserve(descriptors.size());
    for (auto const& part : contributions) {
        auto declaration =
            std::find_if(descriptors.begin(), descriptors.end(),
                         [&](auto const& item) { return item.id == part.module_id; });
        if (part.module_id == "memory" || declaration == descriptors.end())
            return refuse(manifest::Code::module_set, part.module_id);
        if (std::find(seen.begin(), seen.end(), part.module_id) != seen.end())
            return refuse(manifest::Code::duplicate_module, part.module_id);
        if (declaration->schema != part.schema_version)
            return refuse(manifest::Code::unsupported_schema, part.module_id);
        if (part.payload.bytes.empty())
            return refuse(manifest::Code::invalid_payload, part.module_id);
        if (part.payload.bytes.size() > max_record - total)
            return refuse(manifest::Code::invalid_payload, part.module_id, {Code::overflow});
        total += part.payload.bytes.size();
        if (validate_payloads) {
            auto decoded = decode_value(part.payload.bytes);
            if (!decoded.failure.ok())
                return refuse(manifest::Code::invalid_payload, part.module_id, decoded.failure);
            if (!decoded.value.is_object())
                return refuse(manifest::Code::invalid_payload, part.module_id, {Code::invalid});
        }
        seen.push_back(part.module_id);
    }
    for (auto const& declaration : descriptors)
        if (declaration.id != "memory" &&
            std::find(seen.begin(), seen.end(), declaration.id) == seen.end())
            return refuse(manifest::Code::module_set, declaration.id);
    return PreparedModules{std::move(contributions)};
}
MemoryCheckpointAdmission
MemoryCheckpoint::begin_save(ColdMemory& memory, std::string stage,
                             std::vector<ModuleContribution> contributions, bool rebase,
                             std::optional<SnapshotCustodyProof> proof) noexcept {
    auto admitted = save_admission();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    auto prepared = prepare_modules(std::move(contributions), false);
    if (auto* failure = std::get_if<MemoryCheckpointAdmission>(&prepared))
        return std::move(*failure);
    return begin_save_prepared(memory, std::move(stage),
                               std::get<PreparedModules>(std::move(prepared)), rebase,
                               std::move(proof));
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_save_prepared(
    ColdMemory& memory, std::string stage, PreparedModules prepared, bool rebase,
    std::optional<SnapshotCustodyProof> proof, bool allow_queue) noexcept {
    auto admitted = save_admission();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    auto contributions = std::move(prepared.values);
    auto const& descriptors = restore_.descriptors.current;
    if (!memory.records || !memory.metadata || !memory.cut)
        return {MemoryCheckpointCode::unavailable};
    auto table = memory.records->identity();
    if (!table.outcome || !table.table) {
        admitted.code = MemoryCheckpointCode::history;
        admitted.history = table.outcome;
        return admitted;
    }
    if (bound_table_ && bound_table_ != table.table)
        return {MemoryCheckpointCode::graph_mismatch};
    // One native owner receipt contains the committed cut plus diagnostic
    // abandoned compact state. Never infer it from facade run bookkeeping.
    auto facts = memory.cut->checkpoint_facts();
    if (facts.status != Status::ok || !facts.stamp) {
        admitted.code = MemoryCheckpointCode::cut;
        admitted.cut = facts.status == Status::ok ? Status::invalid : facts.status;
        return admitted;
    }
    auto const& stamp = *facts.stamp;
    // Physical-history cut validation uses the existing native closed-prefix
    // guard. No new history mutation or publication takes place here.
    auto verified = memory.records->capture_frozen_span({stamp.whole, stamp.intra}, stamp.cut_id);
    if (!verified.outcome) {
        admitted.code = MemoryCheckpointCode::history;
        admitted.history = verified.outcome;
        return admitted;
    }
    memory_metadata::HistoryRootRecord root{
        stamp.incarnation, stamp.cut_id,     stamp.whole, stamp.intra,
        stamp.revision,    stamp.generation, {}};
    if (facts.abandoned)
        root.abandoned.emplace(memory_metadata::AbandonedRun{
            std::move(facts.abandoned->run_id),
            facts.abandoned->phase == RunPhase::running ? "running" : "ready"});
    auto metadata = memory.metadata->capture({std::move(root)});
    if (metadata.code != memory_metadata::Code::ok || !metadata.value) {
        admitted.code = MemoryCheckpointCode::metadata;
        admitted.metadata = metadata.code == memory_metadata::Code::ok
                                ? memory_metadata::Code::invalid_wire
                                : metadata.code;
        return admitted;
    }
    auto capture = memory.records->checkpoint(capture_cursor_ ? *capture_cursor_ : cursor_);
    if (!capture.outcome) {
        admitted.code = MemoryCheckpointCode::history;
        admitted.history = capture.outcome;
        return admitted;
    }
    auto references = ir::parse_json(capture.references);
    auto* rows = std::get_if<ir::Json>(&references);
    if (!rows || !rows->is_array()) {
        admitted.code = MemoryCheckpointCode::history;
        admitted.history = {TableCode::schema, "invalid native checkpoint reference inventory"};
        return admitted;
    }
    // Checkpoint capture cannot create file authority. A reference-bearing
    // point must join the actual recovered Execution ledger custody and its
    // exact detached contribution, along with the current History inventory.
    if (proof || !rows->empty())
        if (!proof ||
            !proof->matches(*rows, contributions, capture.cursor.table, capture.cursor.keys))
            return {MemoryCheckpointCode::reference_owner};
    if (!stored_spec_.empty() && stored_spec_ != manifest_.digest)
        rebase = true;
    if (allow_queue) {
        // Snapshot custody, background acknowledgements, journal rebase and a
        // faulted queue need the exact joined barrier path; no silent fallback
        // inside the storage lane.
        if (proof || rebase || !rows->empty() || !metadata.value->background_ids.empty() ||
            round_phase_.state() == RoundQueuePhaseMachine::State::Faulted)
            return admitted;
        auto shell_payload = encode_value(Json{{"l1_turns", Json::array()}});
        if (!shell_payload.failure.ok())
            return storage_failure(shell_payload.failure);
        auto module = std::find_if(descriptors.begin(), descriptors.end(),
                                   [](auto const& item) { return item.id == "memory"; });
        contributions.push_back({module->id, module->schema, {std::move(shell_payload.value)}});
        SnapshotShellQuery queued_shell{{restore_.descriptors.host, restore_.descriptors.host,
                                         std::move(stage), *sequence_ + 1, 1, manifest_.digest},
                                        std::move(contributions)};
        auto queued =
            lane_->submit_round_queued(HistoryShellValue(std::move(queued_shell)),
                                       {std::move(capture.payload)}, std::move(*metadata.value));
        if (!queued.ok()) {
            // The caller owns the ordinary joined fallback when the bounded/lane
            // admission cannot accept this round; no write or partial receipt exists.
            if (queued.code == Code::busy || queued.code == Code::unavailable)
                return admitted;
            return storage_failure(queued);
        }
        if (!round_phase_.dispatch<RoundQueuePhaseMachine::Event::Queue>())
            return storage_failure({Code::invalid});
        round_queue_active_ = true;
        capture_cursor_ = capture.cursor;
        queued_cursor_ = capture.cursor;
        queued_cut_ = stamp;
        admitted = {};
        admitted.queued = true;
        return admitted;
    }
    auto shell_payload = encode_value(Json{{"l1_turns", Json::array()}});
    if (!shell_payload.failure.ok())
        return storage_failure(shell_payload.failure);
    auto module = std::find_if(descriptors.begin(), descriptors.end(),
                               [](auto const& item) { return item.id == "memory"; });
    contributions.push_back({module->id, module->schema, {std::move(shell_payload.value)}});
    SnapshotShellQuery shell{{restore_.descriptors.host, restore_.descriptors.host,
                              std::move(stage), *sequence_ + 1, 1, manifest_.digest},
                             std::move(contributions)};
    auto receipt = lane_->submit_history_metadata(
        HistoryShellValue(std::move(shell)), {std::move(capture.payload)},
        std::move(*metadata.value), rebase, background::acknowledge);
    if (!receipt.failure.ok())
        return storage_failure(receipt.failure);
    pending_.emplace(
        Pending{Operation::save, receipt.ticket.value, std::move(capture.cursor), {}, stamp});
    admitted.ticket = receipt.ticket.value;
    admitted.fd = lane_->wake_fd();
    return admitted;
}
MemorySaveJoin MemoryCheckpoint::take_save(std::uint64_t ticket) noexcept {
    if (!on_owner() || !lane_)
        return {{Code::unavailable}};
    if (!pending_ || pending_->operation != Operation::save || pending_->ticket != ticket)
        return {{Code::stale}};
    auto value = lane_->take({ticket});
    if (!value.ready)
        return {value.transport};
    auto capture = std::move(pending_->candidate);
    auto observed_cut = std::move(pending_->cut);
    pending_.reset();
    if (round_queue_active_) {
        bool const ok = value.transport.ok() && value.reply.failure.ok();
        if (ok) {
            if (!round_phase_.dispatch<RoundQueuePhaseMachine::Event::BarrierJoined>())
                return {value.transport, true, {Failure{Code::invalid}}};
        } else if (round_phase_.state() == RoundQueuePhaseMachine::State::Queued)
            (void)round_phase_.dispatch<RoundQueuePhaseMachine::Event::StorageFailed>();
        (void)lane_->finish_round_queue();
        round_queue_active_ = false;
        capture_cursor_.reset();
        queued_cursor_.reset();
        queued_cut_.reset();
    }
    if (value.transport.ok() && value.reply.failure.ok()) {
        // A no-op durable receipt may advance the exact capture cursor without
        // changing the journal sequence. Both are journal-owned observations.
        sequence_ = value.reply.sequence;
        stored_spec_ = value.reply.runtime_spec_hash;
        bound_table_ = capture.table;
        cursor_ = std::move(capture);
        durable_cut_ = std::move(observed_cut);
        restored_archive_cursor_.reset();
    } else {
        // In particular an unknown/committed-with-error extent is never
        // automatically resubmitted. Preserve the physical receipt below and
        // require explicit authenticated observation before another write.
        invalidate();
    }
    return {value.transport, true, std::move(value.reply)};
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_round_save_queued(
    ColdMemory& memory, std::string stage, std::vector<ModuleContribution> contributions,
    bool rebase, std::optional<SnapshotCustodyProof> proof) noexcept {
    auto admitted = save_admission();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    auto prepared = prepare_modules(std::move(contributions), false);
    if (auto* failure = std::get_if<MemoryCheckpointAdmission>(&prepared))
        return std::move(*failure);
    return begin_save_prepared(memory, std::move(stage),
                               std::get<PreparedModules>(std::move(prepared)), rebase,
                               std::move(proof), true);
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_round_flush() noexcept {
    auto admitted = save_admission();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    if (!round_queue_active_)
        return {MemoryCheckpointCode::busy};
    auto receipt = lane_->submit_round_flush();
    if (!receipt.failure.ok())
        return storage_failure(receipt.failure);
    pending_.emplace(Pending{Operation::round_flush, receipt.ticket.value, {}, {}, {}, {}, 0});
    admitted.ticket = receipt.ticket.value;
    admitted.fd = lane_->wake_fd();
    return admitted;
}
MemorySaveJoin MemoryCheckpoint::take_round_flush(std::uint64_t ticket) noexcept {
    if (!on_owner() || !lane_)
        return {{Code::unavailable}};
    if (!pending_ || pending_->operation != Operation::round_flush || pending_->ticket != ticket)
        return {{Code::stale}};
    auto value = lane_->take({ticket});
    if (!value.ready)
        return {value.transport};
    pending_.reset();
    bool const ok = value.transport.ok() && value.reply.failure.ok();
    if (round_queue_active_) {
        if (ok) {
            if (!round_phase_.dispatch<RoundQueuePhaseMachine::Event::FlushJoined>())
                return {value.transport, true, {Failure{Code::invalid}}};
        } else if (round_phase_.state() == RoundQueuePhaseMachine::State::Queued)
            (void)round_phase_.dispatch<RoundQueuePhaseMachine::Event::StorageFailed>();
        (void)lane_->finish_round_queue();
        round_queue_active_ = false;
    }
    auto cursor = std::move(queued_cursor_);
    auto cut = std::move(queued_cut_);
    capture_cursor_.reset();
    queued_cursor_.reset();
    queued_cut_.reset();
    if (!ok) {
        invalidate();
        return {value.transport, true, std::move(value.reply)};
    }
    sequence_ = value.reply.sequence;
    if (cursor) {
        bound_table_ = cursor->table;
        cursor_ = std::move(*cursor);
    }
    if (cut)
        durable_cut_ = std::move(*cut);
    restored_archive_cursor_.reset();
    return {value.transport, true, std::move(value.reply)};
}
MemoryCheckpointAdmission
MemoryCheckpoint::begin_reset(ColdMemory& source, std::string operation, std::string timezone,
                              std::vector<ModuleContribution> fresh,
                              std::optional<LogicalRetirementProof> proof,
                              std::optional<SnapshotResetProof> snapshots,
                              std::optional<snapshot_retirement::Plan> cleanup) noexcept {
    auto admitted = save_admission();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    if (round_queue_active_)
        return {MemoryCheckpointCode::busy};
    if (!*sequence_ || !bound_table_ || !durable_cut_)
        return {MemoryCheckpointCode::unobserved};
    if (operation.empty() || operation.size() > 256 || timezone.empty() ||
        !ir::valid_utf8(operation) || !ir::valid_utf8(timezone))
        return {MemoryCheckpointCode::history, {}, {TableCode::invalid, "invalid reset identity"}};
    if (archive_calendar::resolve({timezone, {}}).code != archive_calendar::Code::ok)
        return {MemoryCheckpointCode::archive,
                {},
                {TableCode::invalid, "invalid reset archive timezone"}};
    if (!source.records || !source.cut || !source.metadata)
        return {MemoryCheckpointCode::unavailable};
    auto table = source.records->identity();
    if (!table.outcome)
        return {MemoryCheckpointCode::history, {}, table.outcome};
    if (table.table != bound_table_)
        return {MemoryCheckpointCode::graph_mismatch};
    auto facts = source.cut->checkpoint_facts();
    if (facts.status != Status::ok || !facts.stamp || *facts.stamp != *durable_cut_ ||
        facts.abandoned)
        return {MemoryCheckpointCode::cut,
                {},
                {},
                facts.status == Status::ok ? Status::stale : facts.status};
    auto observed = restored_archive_cursor_ ? *restored_archive_cursor_ : cursor_;
    auto membership = source.records->archive_membership(observed);
    if (!membership.outcome)
        return {MemoryCheckpointCode::history, {}, membership.outcome};
    auto archive = source.records->checkpoint_reset_archive(
        {operation, facts.stamp->incarnation, std::move(timezone)});
    if (!archive.checkpoint.outcome)
        return {MemoryCheckpointCode::history, {}, archive.checkpoint.outcome};
    if (!archive.archive_outcome)
        return {MemoryCheckpointCode::history, {}, archive.archive_outcome};
    if (!archive.batch || !archive.legacy_rows.empty())
        return {MemoryCheckpointCode::archive,
                {},
                {TableCode::unsupported, "reset archive requires current calendar format"}};
    if (archive.checkpoint.cursor.table != observed.table ||
        archive.checkpoint.cursor.keys != observed.keys)
        return {MemoryCheckpointCode::history,
                {},
                {TableCode::stale, "reset archive source differs from checkpoint"}};
    // No physical reference can be detached merely by presenting a fresh
    // module. It must come from the actual owner, and its exact successor
    // preserves every record while transferring the retired history subset.
    if (snapshots) {
        auto parsed = ir::parse_json(archive.checkpoint.references);
        auto* rows = std::get_if<ir::Json>(&parsed);
        if (!proof || !rows ||
            !snapshots->matches(*rows, fresh, archive.checkpoint.cursor.table,
                                archive.checkpoint.cursor.keys))
            return {MemoryCheckpointCode::reference_owner};
    }
    if (auto references = reference_retirement(source, {}, proof, snapshots.has_value());
        references.code != MemoryCheckpointCode::ok)
        return references;
    if (auto artifacts = passive_reset_artifact_admission(source);
        artifacts.code != MemoryCheckpointCode::ok)
        return artifacts;
    if (proof && !proof->matches_contributions(fresh))
        return {MemoryCheckpointCode::reference_owner};
    auto cleanup_count = cleanup ? cleanup->count() : 0;
    if (cleanup) {
        auto execution = std::ranges::find(fresh, "execution", &ModuleContribution::module_id);
        if (!snapshots || !cleanup_count || snapshots->pending() != cleanup_count ||
            execution == fresh.end() || !cleanup->matches_source(execution->payload.bytes))
            return {MemoryCheckpointCode::reference_owner};
    }

    auto modules = prepare_modules(std::move(fresh), true);
    if (auto* refused = std::get_if<MemoryCheckpointAdmission>(&modules))
        return std::move(*refused);
    auto empty = empty_memory();
    if (std::holds_alternative<ColdRestoreCode>(empty))
        return {MemoryCheckpointCode::cut, {}, {}, Status::invalid};
    auto replacement = std::get<std::unique_ptr<ColdMemory>>(std::move(empty));
    auto next = replacement->cut->checkpoint_facts();
    if (next.status != Status::ok || !next.stamp || next.abandoned ||
        next.stamp->incarnation == facts.stamp->incarnation)
        return {MemoryCheckpointCode::cut,
                {},
                {},
                next.status == Status::ok ? Status::invalid : next.status};
    auto stamp = *next.stamp;
    auto metadata =
        replacement->metadata->capture({memory_metadata::HistoryRootRecord{stamp.incarnation,
                                                                           stamp.cut_id,
                                                                           stamp.whole,
                                                                           stamp.intra,
                                                                           stamp.revision,
                                                                           stamp.generation,
                                                                           {}}});
    if (metadata.code != memory_metadata::Code::ok || !metadata.value)
        return {MemoryCheckpointCode::metadata,
                {},
                {},
                {},
                metadata.code == memory_metadata::Code::ok ? memory_metadata::Code::invalid_wire
                                                           : metadata.code};
    auto capture = replacement->records->checkpoint({});
    if (!capture.outcome)
        return {MemoryCheckpointCode::history, {}, capture.outcome};
    if (!capture.cursor.table || !capture.cursor.keys.empty() || capture.references != "[]")
        return {MemoryCheckpointCode::history,
                {},
                {TableCode::invalid, "reset successor is not fresh"}};
    auto contributions = std::get<PreparedModules>(std::move(modules)).values;
    auto payload = encode_value(Json{{"l1_turns", Json::array()}});
    if (!payload.failure.ok())
        return storage_failure(payload.failure);
    contributions.push_back({"memory", "6", {std::move(payload.value)}});
    SnapshotShellQuery shell{{restore_.descriptors.host, restore_.descriptors.host,
                              "resident_reset", *sequence_ + 1, 1, manifest_.digest},
                             std::move(contributions)};
    archive_outbox::Checkpoint prior{
        facts.stamp->incarnation, {}, std::move(membership.compact_ids)};
    prior.live.reserve(membership.live.size());
    for (auto& id : membership.live)
        prior.live.emplace_back(prior.incarnation, std::move(id));
    auto receipt = lane_->submit_reset_commit({*sequence_,
                                               std::move(prior),
                                               std::move(*archive.batch),
                                               stamp.incarnation,
                                               HistoryShellValue(std::move(shell)),
                                               {std::move(capture.payload)},
                                               std::move(*metadata.value),
                                               std::move(cleanup)});
    if (!receipt.failure.ok())
        return storage_failure(receipt.failure);
    pending_.emplace(Pending{Operation::reset,
                             receipt.ticket.value,
                             std::move(capture.cursor),
                             {},
                             std::move(stamp),
                             std::move(replacement),
                             cleanup_count});
    admitted.ticket = receipt.ticket.value;
    admitted.fd = lane_->archive_wake_fd();
    return admitted;
}
MemoryResetJoin MemoryCheckpoint::take_reset(std::uint64_t ticket) noexcept {
    if (!on_owner() || !lane_)
        return {{Code::unavailable}};
    if (!pending_ || pending_->operation != Operation::reset || pending_->ticket != ticket)
        return {{Code::stale}};
    auto joined = lane_->take_archive({ticket});
    if (!joined.ready)
        return {joined.transport};
    auto candidate = std::move(*pending_);
    pending_.reset();
    auto* receipt = std::get_if<ResetStorageReceipt>(&joined.reply);
    if (!receipt) {
        invalidate();
        return {{Code::invalid}, true};
    }
    bool committed = joined.transport.ok() && sequence_ && candidate.replacement && candidate.cut &&
                     receipt->source_guard.ok() && receipt->source_release.ok() && receipt->prior &&
                     reset_archive_complete(*receipt->prior) && receipt->staged &&
                     reset_archive_committed(*receipt->staged) && receipt->targeted &&
                     reset_archive_committed(*receipt->targeted) && receipt->saved &&
                     receipt->saved->failure.ok() && receipt->saved->changed &&
                     receipt->saved->sequence == *sequence_ + 1 &&
                     receipt->saved->runtime_spec_hash == manifest_.digest &&
                     receipt->target_guard.ok() && receipt->target_release.ok() &&
                     receipt->reconciled;
    if (!committed) {
        invalidate();
        return {joined.transport, true, std::move(*receipt)};
    }
    sequence_ = receipt->saved->sequence;
    stored_spec_ = receipt->saved->runtime_spec_hash;
    bound_table_ = candidate.candidate.table;
    cursor_ = std::move(candidate.candidate);
    durable_cut_ = std::move(candidate.cut);
    restored_archive_cursor_.reset();
    staged_.reset();
    Failure cleanup_failure{};
    if (!reset_archive_complete(*receipt->reconciled) ||
        receipt->phase != ResetCommitMachine::State::Done)
        reset_archive_debt_ = sequence_;
    else if (candidate.cleanup_count || receipt->cleanup) {
        if (receipt->cleanup &&
            receipt->cleanup->matches(*sequence_, candidate.cleanup_count, stored_spec_))
            sequence_ = receipt->cleanup->journal.sequence;
        else {
            cleanup_failure = receipt->cleanup && !receipt->cleanup->journal.failure.ok()
                                  ? receipt->cleanup->journal.failure
                                  : Failure{Code::invalid};
            invalidate();
        }
    }
    // The initial reset graph is returned even if the subsequent archive
    // or cleanup acknowledgement failed. No further ingress is admitted
    // until the exact durable head has been recovered.
    return {joined.transport, true, std::move(*receipt), std::move(candidate.replacement),
            cleanup_failure};
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_compact_archive(
    ColdMemory const& memory, MemoryArchiveSource source, std::string run, std::string candidate,
    std::string timezone, std::optional<FixedPreambleCommit> next_preamble) noexcept {
    auto admitted = status();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    if (pending_)
        return {MemoryCheckpointCode::busy};
    if (round_queue_active_)
        return {MemoryCheckpointCode::busy};
    if (reset_archive_debt_ || active_compact_debt_)
        return {MemoryCheckpointCode::archive};
    if (!sequence_ || !*sequence_ || !bound_table_)
        return {MemoryCheckpointCode::unobserved};
    if (!memory.records || !memory.cut || !memory.metadata)
        return {MemoryCheckpointCode::unavailable};
    auto table = memory.records->identity();
    if (!table.outcome)
        return {MemoryCheckpointCode::history, {}, table.outcome};
    if (table.table != bound_table_ || !source.pin.value || source.pin.value->table != table.table)
        return {MemoryCheckpointCode::graph_mismatch};
    auto facts = memory.cut->checkpoint_facts();
    if (facts.status != Status::ok || !facts.stamp || !facts.abandoned ||
        facts.abandoned->run_id != run || facts.abandoned->phase != RunPhase::ready)
        return {MemoryCheckpointCode::cut,
                {},
                {},
                facts.status == Status::ok ? Status::stale : facts.status};
    auto selected = memory.cut->read_run(run);
    if (selected.status != Status::ok || !selected.run || candidate.empty() ||
        selected.run->candidate_id != candidate || selected.run->phase != RunPhase::ready)
        return {MemoryCheckpointCode::cut,
                {},
                {},
                selected.status == Status::ok ? Status::candidate_conflict : selected.status};
    if (*facts.stamp != source.stamp)
        return {MemoryCheckpointCode::cut, {}, {}, Status::stale};
    auto extent = memory.records->compact_extent(source.stamp, source.active_tail);
    if (auto* failed = std::get_if<TableOutcome>(&extent))
        return {MemoryCheckpointCode::history, {}, *failed};
    auto frozen =
        memory.records->validate_owned_compact_span(source.pin, std::get<OwnerStamp>(extent));
    if (!frozen.outcome)
        return {MemoryCheckpointCode::history, {}, frozen.outcome};
    if (!frozen.seen)
        return {MemoryCheckpointCode::history,
                {},
                {TableCode::stale, "compact archive source changed"}};
    if (next_preamble) {
        auto valid = validate_fixed_preamble_commit(source.stamp, *next_preamble);
        if (!valid)
            return {MemoryCheckpointCode::history, {}, valid};
    }
    // The selected native history proof supplies all archived rows.
    // Calendar projection and authored outbox body are the existing native
    // codec; no compatibility DTO or old-mode fallback enters this owner.
    auto prepared =
        prepare_frozen_archive(source.pin, {run, source.stamp.incarnation, source.pin.stamp,
                                            std::move(timezone), archive_directory_});
    if (!prepared.outcome)
        return {MemoryCheckpointCode::history, {}, prepared.outcome};
    if (prepared.legacy || !prepared.batch || prepared.header.empty())
        return {MemoryCheckpointCode::archive,
                {},
                {TableCode::unsupported, "compact archive requires current calendar format"}};
    auto receipt = lane_->submit_archive_current({std::move(*prepared.batch), true});
    if (!receipt.failure.ok())
        return storage_failure(receipt.failure);
    staged_.reset();
    pending_.emplace(Pending{
        Operation::archive_stage,
        receipt.ticket.value,
        {},
        MemoryArchiveStaged{table.table, *sequence_, source.stamp, std::move(run),
                            std::move(candidate), source.pin.stamp, std::move(prepared.header),
                            std::move(next_preamble), std::move(source.active_tail)}});
    admitted.ticket = receipt.ticket.value;
    admitted.fd = lane_->archive_wake_fd();
    return admitted;
}
MemoryArchiveJoin MemoryCheckpoint::take_compact_archive(std::uint64_t ticket) noexcept {
    if (!on_owner() || !lane_)
        return {{Code::unavailable}};
    if (!pending_ || pending_->operation != Operation::archive_stage || pending_->ticket != ticket)
        return {{Code::stale}};
    auto value = lane_->take_archive({ticket});
    if (!value.ready)
        return {value.transport};
    auto staged = std::move(pending_->archive);
    pending_.reset();
    auto* receipt = std::get_if<archive_outbox::Receipt>(&value.reply);
    if (!receipt)
        return {{Code::invalid}, true};
    if (!value.transport.ok() || receipt->code != archive_outbox::Code::ok ||
        receipt->extent != archive_outbox::Extent::committed)
        staged.reset();
    if (staged)
        staged_ = *staged;
    return {value.transport, true, *receipt, std::move(staged)};
}
MemoryCompactInstall MemoryCheckpoint::begin_install_compact_text(
    ColdMemory& memory, MemoryArchiveSource source, std::string run, std::string candidate,
    std::string document, std::string timestamp, std::vector<ModuleContribution> contributions,
    std::optional<LogicalRetirementProof> proof,
    std::optional<SnapshotCompactProof> snapshots) noexcept {
    return begin_install_compact(memory, std::move(source), std::move(run), std::move(candidate),
                                 std::move(document), std::move(timestamp),
                                 std::move(contributions), std::move(proof), std::move(snapshots));
}
MemoryCompactInstall MemoryCheckpoint::begin_install_compact_opaque(
    ColdMemory& memory, MemoryArchiveSource source, std::string run, std::string candidate,
    CompactOpaqueCandidate document, std::string timestamp,
    std::vector<ModuleContribution> contributions, std::optional<LogicalRetirementProof> proof,
    std::optional<SnapshotCompactProof> snapshots) noexcept {
    return begin_install_compact(memory, std::move(source), std::move(run), std::move(candidate),
                                 std::move(document), std::move(timestamp),
                                 std::move(contributions), std::move(proof), std::move(snapshots));
}
MemoryCompactInstall MemoryCheckpoint::begin_install_compact(
    ColdMemory& memory, MemoryArchiveSource source, std::string run, std::string candidate,
    CompactDocument document, std::string timestamp, std::vector<ModuleContribution> contributions,
    std::optional<LogicalRetirementProof> proof,
    std::optional<SnapshotCompactProof> snapshots) noexcept {
    auto admitted = status();
    if (admitted.code != MemoryCheckpointCode::ok)
        return {admitted};
    if (pending_)
        return {{MemoryCheckpointCode::busy}};
    if (round_queue_active_)
        return {{MemoryCheckpointCode::busy}};
    if (reset_archive_debt_ || active_compact_debt_)
        return {{MemoryCheckpointCode::archive}};
    if (!sequence_ || !*sequence_ || !bound_table_)
        return {{MemoryCheckpointCode::unobserved}};
    if (!memory.records || !memory.cut || !memory.metadata)
        return {{MemoryCheckpointCode::unavailable}};
    auto table = memory.records->identity();
    if (!table.outcome)
        return {{MemoryCheckpointCode::history, {}, table.outcome}};
    if (table.table != bound_table_ || !source.pin.value || source.pin.value->table != table.table)
        return {{MemoryCheckpointCode::graph_mismatch}};
    if (!staged_ || staged_->table != table.table || staged_->checkpoint_sequence != *sequence_ ||
        staged_->cut != source.stamp || staged_->run != run || staged_->candidate != candidate ||
        staged_->source_stamp != source.pin.stamp || staged_->active_tail != source.active_tail)
        return {{MemoryCheckpointCode::archive}};
    // The enclosing graph must supply its complete snapshot before any
    // table/cut publication. Known malformed passive module objects are
    // refused here while the staged archive and original graph remain intact.
    if (proof && !proof->matches_contributions(contributions))
        return {{MemoryCheckpointCode::reference_owner}};
    if (snapshots && (!proof || !snapshots->matches_contributions(contributions)))
        return {{MemoryCheckpointCode::reference_owner}};
    auto modules = prepare_modules(std::move(contributions), true);
    if (auto* failure = std::get_if<MemoryCheckpointAdmission>(&modules))
        return {std::move(*failure)};
    auto facts = memory.cut->checkpoint_facts();
    if (facts.status != Status::ok || !facts.stamp || *facts.stamp != source.stamp ||
        !facts.abandoned || facts.abandoned->run_id != run ||
        facts.abandoned->phase != RunPhase::ready)
        return {{MemoryCheckpointCode::cut,
                 {},
                 {},
                 facts.status == Status::ok ? Status::stale : facts.status}};
    auto selected = memory.cut->read_run(run);
    if (selected.status != Status::ok || !selected.run || selected.run->phase != RunPhase::ready ||
        selected.run->candidate_id != candidate)
        return {{MemoryCheckpointCode::cut,
                 {},
                 {},
                 selected.status == Status::ok ? Status::candidate_conflict : selected.status}};
    auto extent = memory.records->compact_extent(source.stamp, source.active_tail);
    if (auto* failed = std::get_if<TableOutcome>(&extent))
        return {{MemoryCheckpointCode::history, {}, *failed}};
    auto prospective = std::get<OwnerStamp>(extent);
    auto span = memory.records->validate_owned_compact_span(source.pin, prospective);
    if (!span.outcome)
        return {{MemoryCheckpointCode::history, {}, span.outcome}};
    if (!span.seen)
        return {{MemoryCheckpointCode::history,
                 {},
                 {TableCode::stale, "compact install source changed"}}};
    // Revalidate immediately before retirement, even when a preflight was
    // successful. History source and live references remain authoritative.
    if (auto references = reference_retirement_admission(memory, source.pin.value->turns.size(),
                                                         proof, snapshots);
        references.code != MemoryCheckpointCode::ok)
        return {std::move(references)};
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    auto meta = memory.metadata->read();
    if (meta.code != memory_metadata::Code::ok)
        return {{MemoryCheckpointCode::metadata, {}, {}, {}, meta.code}};
    if (source.stamp.revision == max || source.stamp.generation == max ||
        meta.context_epoch == max || *sequence_ == max)
        return {{MemoryCheckpointCode::overflow}};
    if (run.empty() || run.size() > 256 || timestamp.empty() || !ir::valid_utf8(run) ||
        !ir::valid_utf8(timestamp))
        return {{MemoryCheckpointCode::history,
                 {},
                 {TableCode::invalid, "invalid compact publication identity"}}};
    if (std::any_of(meta.receipts.begin(), meta.receipts.end(),
                    [&](auto const& receipt) { return receipt.op_id == run; }))
        return {
            {MemoryCheckpointCode::metadata, {}, {}, {}, memory_metadata::Code::identity_mismatch}};
    auto summary_id = "compact-summary:" + run;
    ir::Message message{ir::Role::assistant, {}, summary_id};
    message.semantic_kind = "runtime_context_summary";
    if (auto* text = std::get_if<std::string>(&document)) {
        auto validated = prepare_compact_text(std::move(*text));
        if (auto* error = std::get_if<CompactCandidateFailure>(&validated))
            return {{MemoryCheckpointCode::history,
                     {},
                     {TableCode::schema, "compact candidate refused"}},
                    false,
                    std::move(*error)};
        auto seed = std::get<CompactTextCandidate>(std::move(validated));
        if (seed.identity != candidate)
            return {{MemoryCheckpointCode::cut, {}, {}, Status::candidate_conflict}};
        message.parts.emplace_back(ir::Text{std::move(seed.rendered)});
        message.owner.conversation.text_summary = std::move(seed.summary);
    } else {
        auto seed = std::get<CompactOpaqueCandidate>(std::move(document));
        auto exact = opaque_identity(seed.replay);
        if (auto* error = std::get_if<CompactCandidateFailure>(&exact))
            return {{MemoryCheckpointCode::history,
                     {},
                     {TableCode::schema, "opaque compact candidate refused"}},
                    false,
                    std::move(*error)};
        if (seed.identity != candidate || std::get<std::string>(exact) != candidate)
            return {{MemoryCheckpointCode::cut, {}, {}, Status::candidate_conflict}};
        message.replay.emplace(std::move(seed.replay));
    }
    auto archive = ir::parse_json(staged_->header);
    auto* header = std::get_if<ir::Json>(&archive);
    if (!header || !header->is_object())
        return {{MemoryCheckpointCode::archive}};
    message.owner.conversation.archive_reference =
        ir::import_summary_archive_reference(std::move(*header));
    auto sealed = ir::NativeValues::seal_messages({std::move(message)});
    if (auto* error = std::get_if<ir::Error>(&sealed))
        return {{MemoryCheckpointCode::history, {}, table_error(*error)}};
    auto prepared = memory.records->prepare_owned_compact_install(
        source.pin, prospective,
        {"compact-summary", TurnState::settled, 0,
         ir::Json{{"compact_retained_result_refs", ir::Json::array()}},
         std::get<ir::MessageBatch>(std::move(sealed))},
        false, staged_->next_preamble);
    if (!prepared.outcome)
        return {{MemoryCheckpointCode::history, {}, prepared.outcome}};
    MemoryCompactInstall result;
    auto reject_table = [&](MemoryCheckpointAdmission failure) {
        result.admission = failure;
        auto aborted = memory.records->abort(prepared.ticket);
        if (!aborted)
            result.abort_table = aborted;
    };
    auto next = source.stamp;
    next.cut_id = "compact-cut:" + run;
    next.whole = 1;
    next.intra = 0;
    ++next.revision;
    ++next.generation;
    // Prepare metadata before publication. The unique detached owner can be
    // swapped without allocation after both generated publications.
    auto replacement = std::make_unique<memory_metadata::Owner>();
    auto old_epoch = meta.context_epoch;
    meta.receipts.push_back({run,
                             "committed",
                             old_epoch,
                             old_epoch + 1,
                             summary_id,
                             source.pin.stamp,
                             "compact-summary",
                             0,
                             prepared.retired,
                             {},
                             "ok",
                             std::move(timestamp)});
    auto metadata = replacement->replace(
        {old_epoch + 1, std::move(meta.background_ids), std::move(meta.receipts), {}});
    if (metadata.code != memory_metadata::Code::ok) {
        reject_table({MemoryCheckpointCode::metadata, {}, {}, {}, metadata.code});
        return result;
    }
    auto reservation = memory.cut->prepare(Change::install, source.stamp, next, run, candidate);
    if (reservation.status != Status::ok) {
        reject_table({MemoryCheckpointCode::cut, {}, {}, reservation.status});
        return result;
    }
    auto can_publish = memory.cut->check_publish(reservation.ticket);
    if (can_publish != Status::ok) {
        reject_table({MemoryCheckpointCode::cut, {}, {}, can_publish});
        result.abort_cut = memory.cut->abort(reservation.ticket);
        return result;
    }
    // Single owner thread, no reentry or external effect between publication
    // of the validated table candidate and its reserved generated cut.
    auto history = memory.records->publish(prepared.ticket);
    if (!history) {
        reject_table({MemoryCheckpointCode::history, {}, history});
        result.abort_cut = memory.cut->abort(reservation.ticket);
        return result;
    }
    result.history_published = true;
    auto published = memory.cut->publish(reservation.ticket);
    if (published.status != Status::ok) {
        result.admission = {MemoryCheckpointCode::cut, {}, {}, published.status};
        invalidate();
        return result;
    }
    memory.metadata.swap(replacement);
    result.installed = true;
    std::erase_if(memory.conversation_turns, [&](auto const& id) {
        return std::ranges::find(prepared.retired, id) != prepared.retired.end();
    });
    staged_.reset();
    result.cut = std::move(next);
    result.retired = std::move(prepared.retired);
    if (source.active_tail) {
        if (prepared.active_successor.value)
            source.active_tail->token = prepared.active_successor.value;
        result.active_successor.value = source.active_tail->token;
        auto retained =
            memory.records->validate_owned_compact_boundary(*result.cut, source.active_tail);
        if (!retained) {
            result.admission = {MemoryCheckpointCode::history, {}, retained};
            invalidate();
            return result;
        }
    }
    auto expected_sequence = *sequence_ + 1;
    // The detached Execution candidate conserves all original records
    // and holds debt for the retired prefix. Memory now owns only the
    // exact retained History references; no physical effect is authorized
    // until this checkpoint has joined successfully.
    std::optional<SnapshotCustodyProof> retained;
    if (snapshots) {
        retained = snapshots->retained();
        memory.references.references = snapshots->retained_references();
    }
    result.admission = begin_save_prepared(memory, "resident_checkpoint",
                                           std::get<PreparedModules>(std::move(modules)), false,
                                           std::move(retained));
    if (source.active_tail)
        active_compact_debt_.emplace(
            ActiveCompactDebt{expected_sequence, *result.cut, std::move(*source.active_tail)});
    return result;
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_archive_reconcile(
    ColdMemory& memory, std::optional<snapshot_retirement::Plan> cleanup) noexcept {
    auto admitted = status();
    if (admitted.code != MemoryCheckpointCode::ok)
        return admitted;
    if (pending_)
        return {MemoryCheckpointCode::busy};
    if (round_queue_active_)
        return {MemoryCheckpointCode::busy};
    if (!sequence_ || !*sequence_ || !bound_table_ || !durable_cut_)
        return {MemoryCheckpointCode::unobserved};
    if (!memory.records || !memory.cut || !memory.metadata)
        return {MemoryCheckpointCode::unavailable};
    auto table = memory.records->identity();
    if (!table.outcome)
        return {MemoryCheckpointCode::history, {}, table.outcome};
    if (table.table != bound_table_)
        return {MemoryCheckpointCode::graph_mismatch};
    auto cut = memory.cut->checkpoint_facts();
    if (cut.status != Status::ok || !cut.stamp || *cut.stamp != *durable_cut_)
        return {MemoryCheckpointCode::cut,
                {},
                {},
                cut.status == Status::ok ? Status::stale : cut.status};
    // An in-flight compact stage must not be retired as stale checkpoint
    // coverage. Normal startup reconciliation uses a closed restored graph.
    if (cut.abandoned)
        return {MemoryCheckpointCode::cut, {}, {}, Status::busy};
    auto const& observed = restored_archive_cursor_ ? *restored_archive_cursor_ : cursor_;
    std::optional<TurnKey> active;
    if (active_compact_debt_) {
        if (*sequence_ != active_compact_debt_->sequence ||
            *durable_cut_ != active_compact_debt_->cut)
            return {MemoryCheckpointCode::archive};
        active = active_compact_debt_->right;
        if (auto valid = memory.records->validate_owned_compact_boundary(*durable_cut_, active);
            !valid)
            return {MemoryCheckpointCode::history, {}, valid};
    }
    auto membership = memory.records->archive_membership(observed, std::move(active));
    if (!membership.outcome)
        return {MemoryCheckpointCode::history, {}, membership.outcome};
    archive_outbox::Checkpoint checkpoint{
        durable_cut_->incarnation, {}, std::move(membership.compact_ids)};
    checkpoint.live.reserve(membership.live.size());
    for (auto& id : membership.live)
        checkpoint.live.emplace_back(checkpoint.incarnation, std::move(id));
    auto cleanup_count = cleanup ? cleanup->count() : 0;
    if (cleanup) {
        // Current and original durable History must both be disjoint from the
        // proposed retired identities. This is cold recovery, not a request
        // preflight, and never supplies a path to the physical effect.
        if (!cleanup_count || memory.references.legacy ||
            !cleanup->disjoint(memory.references.references))
            return {MemoryCheckpointCode::reference_owner};
        auto references = memory.records->initial_snapshot_references();
        if (!references.outcome)
            return {MemoryCheckpointCode::history, {}, references.outcome};
        for (auto const& row : references.rows) {
            auto* pin = std::get_if<ToolReferencePin>(&row);
            if (!pin || !pin->value || pin->value->legacy || !cleanup->disjoint(pin->value->refs))
                return {MemoryCheckpointCode::reference_owner};
        }
    }
    auto receipt =
        lane_->submit_bound_archive(*sequence_, {std::move(checkpoint), true}, std::move(cleanup));
    if (!receipt.failure.ok())
        return storage_failure(receipt.failure);
    pending_.emplace(
        Pending{Operation::archive_reconcile, receipt.ticket.value, {}, {}, {}, {}, cleanup_count});
    admitted.ticket = receipt.ticket.value;
    admitted.fd = lane_->archive_wake_fd();
    return admitted;
}
MemoryArchiveReconcileJoin MemoryCheckpoint::take_archive_reconcile(std::uint64_t ticket) noexcept {
    if (!on_owner() || !lane_)
        return {{Code::unavailable}};
    if (!pending_ || pending_->operation != Operation::archive_reconcile ||
        pending_->ticket != ticket)
        return {{Code::stale}};
    auto value = lane_->take_archive({ticket});
    if (!value.ready)
        return {value.transport};
    auto cleanup_count = pending_->cleanup_count;
    pending_.reset();
    auto* receipt = std::get_if<BoundArchiveReceipt>(&value.reply);
    if (!receipt)
        return {{Code::invalid}, true};
    // A stale/authentication/uncertain head cannot authorize another archive
    // effect or journal save without a new authenticated observation.
    if (!value.transport.ok() ||
        (!receipt->checkpoint.ok() && receipt->checkpoint.code != Code::busy))
        invalidate();
    else if (receipt->checkpoint.ok() && receipt->archive &&
             reset_archive_complete(*receipt->archive)) {
        if (reset_archive_debt_ && sequence_ == reset_archive_debt_)
            reset_archive_debt_.reset();
        if (active_compact_debt_ && sequence_ == active_compact_debt_->sequence)
            active_compact_debt_.reset();
        if (cleanup_count || receipt->cleanup) {
            if (sequence_ && receipt->cleanup &&
                receipt->cleanup->matches(*sequence_, cleanup_count, stored_spec_))
                sequence_ = receipt->cleanup->journal.sequence;
            else {
                receipt->checkpoint = receipt->cleanup && !receipt->cleanup->journal.failure.ok()
                                          ? receipt->cleanup->journal.failure
                                          : Failure{Code::invalid};
                invalidate();
            }
        }
    }
    return {value.transport, true, receipt->checkpoint, std::move(receipt->archive),
            std::move(receipt->cleanup)};
}
MemoryCheckpointView MemoryCheckpoint::view() const {
    if (!on_owner())
        return {MemoryCheckpointCode::wrong_owner};
    auto receipt = status();
    return {receipt.code, sequence_, cursor_};
}
Failure MemoryCheckpoint::close() noexcept {
    if (!on_owner() || !lane_)
        return {Code::unavailable};
    if (pending_ || round_queue_active_)
        return {Code::busy};
    auto result = lane_->close_async();
    if (result.ok()) {
        lane_.reset(); // physically join the FF lane; this is the cold close
        invalidate();
    }
    return result;
}
}
