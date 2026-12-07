#include "memory_checkpoint.hpp"
#include "../persistence/lane.hpp"
#include "../history/frozen_archive.hpp"
#include <limits>
#include <new>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native Memory checkpoint composition must compile without exceptions
#endif

namespace pal::native_v1::bootstrap {
using namespace persistence;
using namespace history;
namespace {
MemoryCheckpointAdmission storage_failure(Failure failure) noexcept { return {MemoryCheckpointCode::storage, failure}; }
}
MemoryCheckpoint::MemoryCheckpoint(std::string runtime_root, Key key, ColdRestoreInput descriptors)
    : restore_(std::move(descriptors)), archive_directory_(runtime_root + (runtime_root.ends_with('/') ? "" : "/") + "data/conversation-history") {
  auto const& query = restore_.descriptors;
  // Do not serialize or write another module's opaque state from this
  // Memory-only composition. The resident coordinator must supply the
  // actual module owners and retain referenced results before that cutover.
  if(query.mode != manifest::Mode::compile || query.current.size() != 1 || query.current.front().id != "memory") {
    manifest_.code = manifest::Code::invalid_descriptor;
    return;
  }
  manifest::Owner owner(1);
  manifest_ = owner.query(query);
  if(manifest_.code != manifest::Code::ok) return;
  lane_.reset(new(std::nothrow) Lane(std::move(runtime_root), std::move(key), false, true));
}
MemoryCheckpoint::~MemoryCheckpoint() = default;
void MemoryCheckpoint::invalidate() noexcept {
  sequence_.reset();
  bound_table_ = 0;
  stored_spec_.clear();
  cursor_ = {};
}
MemoryCheckpointAdmission MemoryCheckpoint::status() const noexcept {
  if(!on_owner()) return {MemoryCheckpointCode::wrong_owner};
  if(manifest_.code != manifest::Code::ok) return {MemoryCheckpointCode::manifest};
  if(!lane_) return {MemoryCheckpointCode::unavailable};
  auto value = lane_->status();
  if(!value.ok()) return storage_failure(value);
  return {};
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_restore() noexcept {
  auto admitted = status();
  if(admitted.code != MemoryCheckpointCode::ok) return admitted;
  if(pending_) return {MemoryCheckpointCode::busy};
  auto receipt = lane_->submit_read(SnapshotReadView::durable);
  if(!receipt.failure.ok()) return storage_failure(receipt.failure);
  invalidate();
  pending_.emplace(Pending{Operation::read, receipt.ticket.value, {}});
  admitted.ticket = receipt.ticket.value;
  admitted.fd = lane_->wake_fd();
  return admitted;
}
MemoryRestoreJoin MemoryCheckpoint::take_restore(std::uint64_t ticket) noexcept {
  if(!on_owner() || !lane_) return {{Code::unavailable}};
  if(!pending_ || pending_->operation != Operation::read || pending_->ticket != ticket) return {{Code::stale}};
  auto value = lane_->take({ticket});
  if(!value.ready) return {value.transport};
  pending_.reset();
  auto sequence = value.reply.sequence;
  auto spec = value.reply.runtime_spec_hash;
  auto restored = prepare_cold_restore(std::move(value.reply), restore_);
  if(restored.code == ColdRestoreCode::prepared) {
    auto identity = restored.memory && restored.memory->records ? restored.memory->records->identity()
                                                                : TableIdentity{{TableCode::invalid, "missing restored history owner"}};
    if(!identity.outcome || !identity.table) {
      restored.code = ColdRestoreCode::history;
      restored.history_failure = identity.outcome;
      restored.memory.reset();
      restored.module_shell.clear();
    } else if(value.transport.ok()) bound_table_ = identity.table;
  }
  if(value.transport.ok() && (restored.code == ColdRestoreCode::prepared || restored.code == ColdRestoreCode::absent)) {
    sequence_ = sequence;
    stored_spec_ = std::move(spec);
  }
  return {value.transport, true, std::move(restored)};
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_save(ColdMemory& memory, std::string stage, bool rebase) noexcept {
  auto admitted = status();
  if(admitted.code != MemoryCheckpointCode::ok) return admitted;
  if(pending_) return {MemoryCheckpointCode::busy};
  if(!sequence_) return {MemoryCheckpointCode::unobserved};
  if(*sequence_ == std::numeric_limits<std::uint64_t>::max()) return {MemoryCheckpointCode::overflow};
  if(!memory.records || !memory.metadata || !memory.cut) return {MemoryCheckpointCode::unavailable};
  auto table = memory.records->identity();
  if(!table.outcome || !table.table) {
    admitted.code = MemoryCheckpointCode::history;
    admitted.history = table.outcome;
    return admitted;
  }
  if(bound_table_ && bound_table_ != table.table) return {MemoryCheckpointCode::graph_mismatch};
  // One native owner receipt contains the committed cut plus diagnostic
  // abandoned compact state. Never infer it from facade run bookkeeping.
  auto facts = memory.cut->checkpoint_facts();
  if(facts.status != Status::ok || !facts.stamp) {
    admitted.code = MemoryCheckpointCode::cut;
    admitted.cut = facts.status == Status::ok ? Status::invalid : facts.status;
    return admitted;
  }
  auto const& stamp = *facts.stamp;
  // Physical-history cut validation uses the existing native closed-prefix
  // guard. No new history mutation or publication takes place here.
  auto verified = memory.records->capture_frozen_span({stamp.whole, stamp.intra}, stamp.cut_id);
  if(!verified.outcome) {
    admitted.code = MemoryCheckpointCode::history;
    admitted.history = verified.outcome;
    return admitted;
  }
  memory_metadata::HistoryRootRecord root{stamp.incarnation, stamp.cut_id, stamp.whole, stamp.intra, stamp.revision, stamp.generation, {}};
  if(facts.abandoned)
    root.abandoned.emplace(
        memory_metadata::AbandonedRun{std::move(facts.abandoned->run_id), facts.abandoned->phase == RunPhase::running ? "running" : "ready"});
  auto metadata = memory.metadata->capture({std::move(root)});
  if(metadata.code != memory_metadata::Code::ok || !metadata.value) {
    admitted.code = MemoryCheckpointCode::metadata;
    admitted.metadata = metadata.code == memory_metadata::Code::ok ? memory_metadata::Code::invalid_wire : metadata.code;
    return admitted;
  }
  auto capture = memory.records->checkpoint(cursor_);
  if(!capture.outcome) {
    admitted.code = MemoryCheckpointCode::history;
    admitted.history = capture.outcome;
    return admitted;
  }
  auto references = ir::parse_json(capture.references);
  auto* rows = std::get_if<ir::Json>(&references);
  if(!rows || !rows->is_array()) {
    admitted.code = MemoryCheckpointCode::history;
    admitted.history = {TableCode::schema, "invalid native checkpoint reference inventory"};
    return admitted;
  }
  // No result-store lease is created by checkpoint capture. This
  // independent owner refuses reference-bearing points until the existing
  // protection transaction is joined; it never drops those references.
  if(!rows->empty()) return {MemoryCheckpointCode::reference_owner};
  auto shell_payload = encode_value(Json{{"l1_turns", Json::array()}});
  if(!shell_payload.failure.ok()) return storage_failure(shell_payload.failure);
  auto const& module = restore_.descriptors.current.front();
  SnapshotShellQuery shell{{restore_.descriptors.host, restore_.descriptors.host, std::move(stage), *sequence_ + 1, 1, manifest_.digest},
                           {{module.id, module.schema, {std::move(shell_payload.value)}}}};
  if(!stored_spec_.empty() && stored_spec_ != manifest_.digest) rebase = true;
  auto receipt = lane_->submit_history_metadata(HistoryShellValue(std::move(shell)), {std::move(capture.payload)}, std::move(*metadata.value), rebase);
  if(!receipt.failure.ok()) return storage_failure(receipt.failure);
  pending_.emplace(Pending{Operation::save, receipt.ticket.value, std::move(capture.cursor)});
  admitted.ticket = receipt.ticket.value;
  admitted.fd = lane_->wake_fd();
  return admitted;
}
MemorySaveJoin MemoryCheckpoint::take_save(std::uint64_t ticket) noexcept {
  if(!on_owner() || !lane_) return {{Code::unavailable}};
  if(!pending_ || pending_->operation != Operation::save || pending_->ticket != ticket) return {{Code::stale}};
  auto value = lane_->take({ticket});
  if(!value.ready) return {value.transport};
  auto capture = std::move(pending_->candidate);
  pending_.reset();
  if(value.transport.ok() && value.reply.failure.ok()) {
    // A no-op durable receipt may advance the exact capture cursor without
    // changing the journal sequence. Both are journal-owned observations.
    sequence_ = value.reply.sequence;
    stored_spec_ = value.reply.runtime_spec_hash;
    bound_table_ = capture.table;
    cursor_ = std::move(capture);
  } else {
    // In particular an unknown/committed-with-error extent is never
    // automatically resubmitted. Preserve the physical receipt below and
    // require explicit authenticated observation before another write.
    invalidate();
  }
  return {value.transport, true, std::move(value.reply)};
}
MemoryCheckpointAdmission MemoryCheckpoint::begin_compact_archive(ColdMemory const& memory, MemoryArchiveSource source, std::string run, std::string candidate,
                                                                  std::string timezone) noexcept {
  auto admitted = status();
  if(admitted.code != MemoryCheckpointCode::ok) return admitted;
  if(pending_) return {MemoryCheckpointCode::busy};
  if(!sequence_ || !*sequence_ || !bound_table_) return {MemoryCheckpointCode::unobserved};
  if(!memory.records || !memory.cut || !memory.metadata) return {MemoryCheckpointCode::unavailable};
  auto table = memory.records->identity();
  if(!table.outcome) return {MemoryCheckpointCode::history, {}, table.outcome};
  if(table.table != bound_table_ || !source.pin.value || source.pin.value->table != table.table) return {MemoryCheckpointCode::graph_mismatch};
  auto facts = memory.cut->checkpoint_facts();
  if(facts.status != Status::ok || !facts.stamp || !facts.abandoned || facts.abandoned->run_id != run || facts.abandoned->phase != RunPhase::ready)
    return {MemoryCheckpointCode::cut, {}, {}, facts.status == Status::ok ? Status::stale : facts.status};
  auto selected = memory.cut->read_run(run);
  if(selected.status != Status::ok || !selected.run || candidate.empty() || selected.run->candidate_id != candidate || selected.run->phase != RunPhase::ready)
    return {MemoryCheckpointCode::cut, {}, {}, selected.status == Status::ok ? Status::candidate_conflict : selected.status};
  if(*facts.stamp != source.stamp || !source.stamp.whole || source.stamp.intra) return {MemoryCheckpointCode::cut, {}, {}, Status::stale};
  auto frozen = memory.records->validate_owned_compact_span(source.pin, source.stamp);
  if(!frozen.outcome) return {MemoryCheckpointCode::history, {}, frozen.outcome};
  if(!frozen.seen) return {MemoryCheckpointCode::history, {}, {TableCode::stale, "compact archive source changed"}};
  // The selected native history proof supplies all archived rows.
  // Calendar projection and authored outbox body are the existing native
  // codec; no compatibility DTO or old-mode fallback enters this owner.
  auto prepared = prepare_frozen_archive(source.pin, {run, source.stamp.incarnation, source.pin.stamp, std::move(timezone), archive_directory_});
  if(!prepared.outcome) return {MemoryCheckpointCode::history, {}, prepared.outcome};
  if(prepared.legacy || !prepared.batch || prepared.header.empty())
    return {MemoryCheckpointCode::archive, {}, {TableCode::unsupported, "compact archive requires current calendar format"}};
  auto receipt = lane_->submit_archive_prepared({std::move(*prepared.batch), true});
  if(!receipt.failure.ok()) return storage_failure(receipt.failure);
  pending_.emplace(
      Pending{Operation::archive_stage,
              receipt.ticket.value,
              {},
              MemoryArchiveStaged{table.table, *sequence_, source.stamp, std::move(run), std::move(candidate), source.pin.stamp, std::move(prepared.header)}});
  admitted.ticket = receipt.ticket.value;
  admitted.fd = lane_->archive_wake_fd();
  return admitted;
}
MemoryArchiveJoin MemoryCheckpoint::take_compact_archive(std::uint64_t ticket) noexcept {
  if(!on_owner() || !lane_) return {{Code::unavailable}};
  if(!pending_ || pending_->operation != Operation::archive_stage || pending_->ticket != ticket) return {{Code::stale}};
  auto value = lane_->take_archive({ticket});
  if(!value.ready) return {value.transport};
  auto staged = std::move(pending_->archive);
  pending_.reset();
  auto* receipt = std::get_if<archive_outbox::Receipt>(&value.reply);
  if(!receipt) return {{Code::invalid}, true};
  if(!value.transport.ok() || receipt->code != archive_outbox::Code::ok || receipt->extent != archive_outbox::Extent::committed) staged.reset();
  return {value.transport, true, *receipt, std::move(staged)};
}
MemoryCheckpointView MemoryCheckpoint::view() const {
  if(!on_owner()) return {MemoryCheckpointCode::wrong_owner};
  auto receipt = status();
  return {receipt.code, sequence_, cursor_};
}
Failure MemoryCheckpoint::close() noexcept {
  if(!on_owner() || !lane_) return {Code::unavailable};
  if(pending_) return {Code::busy};
  auto result = lane_->close_async();
  if(result.ok()) {
    lane_.reset(); // physically join the FF lane; this is the cold close
    invalidate();
  }
  return result;
}
}
