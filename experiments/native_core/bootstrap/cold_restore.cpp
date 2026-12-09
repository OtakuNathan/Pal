#include "cold_restore.hpp"
#include "checkpoint.hpp"
#include "../persistence/values.hpp"
#include <algorithm>
#include <array>
#include <openssl/rand.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native cold restore composition must compile without exceptions
#endif

namespace pal::native_v1::bootstrap {
namespace {
using namespace history;
using namespace persistence;
// The old built-in native graph had no Execution owner or authority.
// Admit only the two known predecessor module rosters at readable
// Memory schema versions, using their exact authenticated fingerprints. This
// is an explicit cold module introduction, not a selection of a live
// graph from stored data. All other manifests use exact admission.
struct RosterAdmission {
  manifest::Query query;
  std::optional<manifest::Receipt> introduced;
};
using RosterChoice = std::variant<RosterAdmission, manifest::Receipt>;
RosterChoice roster_admission(manifest::Query query, ColdRosterUpgrade upgrade, std::string stored_digest) {
  if(upgrade == ColdRosterUpgrade::none) return RosterAdmission{std::move(query)};
  const auto expected = installed_passive_roster();
  if(upgrade != ColdRosterUpgrade::passive_execution_v2 || query.host != "pal:resident" || query.mode != manifest::Mode::compile || query.current != expected ||
     !query.stored.empty() || !query.stored_digest.empty())
    return manifest::Receipt{manifest::Code::invalid_descriptor};
  auto desired = manifest::plan(query);
  if(desired.code != manifest::Code::ok) return desired;
  auto prior = query;
  prior.current.pop_back();
  // Compute known fingerprints from declared historical schema values,
  // never from an attacker-supplied roster. The actual subsequent
  // restore still authenticates the recorded descriptor and payload.
  for(auto const& schema : prior.current.front().readable) {
    auto predecessor = prior;
    predecessor.current.front().schema = schema;
    auto prior_manifest = manifest::plan(predecessor);
    if(prior_manifest.code != manifest::Code::ok) return prior_manifest;
    predecessor.current.pop_back();
    auto memory_manifest = manifest::plan(std::move(predecessor));
    if(memory_manifest.code != manifest::Code::ok) return memory_manifest;
    if(stored_digest == prior_manifest.digest || stored_digest == memory_manifest.digest) return RosterAdmission{std::move(prior), std::move(desired)};
  }
  return RosterAdmission{std::move(query)};
}
// The already admitted predecessor shell has detached History. Add
// only the empty passive v2 clock; never infer old file/result grants
// or fabricate past semantic input identities.
manifest::RecoveryCode introduce_execution(manifest::RecoveryReceipt& receipt, manifest::Receipt target) {
  auto decoded = decode_value(std::move(receipt.snapshot));
  if(!decoded.failure.ok() || !decoded.value.is_object()) return manifest::RecoveryCode::invalid_header;
  auto& shell = decoded.value;
  auto modules = shell.find("modules");
  if(modules == shell.end() || !modules->is_object() || modules->size() != 2 || !modules->contains("memory") || !modules->contains("checklist") ||
     modules->contains("execution"))
    return manifest::RecoveryCode::invalid_manifest;
  modules->emplace(
      "execution",
      Json{{"schema_version", "2"},
           {"payload",
            {{"logical_execution", {{"sessions", Json::object()}}}, {"turn_contexts", Json::object()}, {"result_snapshots", {{"refs", Json::array()}}}}}});
  shell["runtime_spec_hash"] = target.digest;
  auto packed = encode_value(shell);
  if(!packed.failure.ok()) return manifest::RecoveryCode::encode_failure;
  receipt.snapshot = std::move(packed.value);
  receipt.manifest = std::move(target);
  receipt.upgraded = true;
  return manifest::RecoveryCode::ok;
}
std::optional<std::string> random_identity(std::string prefix) noexcept {
  std::array<unsigned char, 6> bytes;
  if(RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) return {};
  constexpr char hex[] = "0123456789abcdef";
  for(auto byte : bytes) {
    prefix += hex[byte >> 4];
    prefix += hex[byte & 15];
  }
  return prefix;
}
}
std::variant<std::unique_ptr<ColdMemory>, ColdRestoreCode> empty_memory() noexcept {
  auto incarnation = random_identity("inc-");
  auto cut_id = random_identity("cut-");
  if(!incarnation || !cut_id) return ColdRestoreCode::cut_identity;
  auto value = std::make_unique<ColdMemory>();
  value->records = std::make_unique<history::TurnTable>();
  value->metadata = std::make_unique<persistence::memory_metadata::Owner>();
  value->cut = std::make_unique<history::CutAuthority>(history::OwnerStamp{std::move(*incarnation), std::move(*cut_id)});
  return value;
}
PrefixPromotion promote_closed_prefix(ColdMemory& memory) noexcept {
  using namespace history;
  if(!memory.records || !memory.cut) return {{TableCode::invalid, "missing native history owner"}};
  auto current = memory.cut->read();
  if(current.status != Status::ok || !current.stamp) return {{}, current.status == Status::ok ? Status::invalid : current.status};
  auto const& prior = *current.stamp;
  SubmissionPosition start{prior.whole, prior.intra};
  auto target = memory.records->promotable(start, false);
  if(!target.outcome) return {target.outcome};
  if(target.position == start) return {};
  if(prior.revision == std::numeric_limits<std::uint64_t>::max()) return {{}, Status::exhausted};
  auto identity = random_identity("cut-");
  if(!identity) return {{}, Status::invalid};
  auto next = OwnerStamp{prior.incarnation, std::move(*identity), target.position.whole, target.position.intra, prior.revision + 1, prior.generation};
  auto prepared = memory.cut->prepare(Change::promote, prior, std::move(next));
  if(prepared.status != Status::ok) return {{}, prepared.status};
  auto published = memory.cut->publish(prepared.ticket);
  if(published.status != Status::ok) return {{}, published.status, memory.cut->abort(prepared.ticket)};
  return {{}, Status::ok, {}, true};
}
ColdRestoreResult prepare_cold_restore(persistence::Reply journal, ColdRestoreInput input) noexcept {
  using namespace history;
  using namespace persistence;
  ColdRestoreResult result{ColdRestoreCode::journal};
  result.sequence = journal.sequence;
  result.journal_failure = journal.failure;
  if(!journal.failure.ok()) return result;
  manifest::Owner manifest_owner(1);
  if(!journal.sequence) {
    result.manifest = manifest_owner.query(input.descriptors);
    if(input.descriptors.mode != manifest::Mode::compile || result.manifest.code != manifest::Code::ok) {
      result.code = ColdRestoreCode::manifest;
      result.manifest_failure = manifest::RecoveryCode::invalid_manifest;
      return result;
    }
    result.code = ColdRestoreCode::absent;
    return result;
  }
  auto choice = roster_admission(std::move(input.descriptors), input.roster_upgrade, journal.runtime_spec_hash);
  result.code = ColdRestoreCode::manifest;
  if(auto* refused = std::get_if<manifest::Receipt>(&choice)) {
    result.manifest = std::move(*refused);
    result.manifest_failure = manifest::RecoveryCode::invalid_manifest;
    return result;
  }
  auto selected = std::get<RosterAdmission>(std::move(choice));
  auto admitted =
      manifest_owner.admit_recovery({std::move(selected.query), journal.sequence, std::move(journal.runtime_spec_hash), std::move(journal.snapshot), true});
  if(admitted.code == manifest::RecoveryCode::ok && selected.introduced) admitted.code = introduce_execution(admitted, std::move(*selected.introduced));
  result.manifest_failure = admitted.code;
  result.manifest = std::move(admitted.manifest);
  if(admitted.code != manifest::RecoveryCode::ok) return result;

  auto candidate = std::make_unique<ColdMemory>();
  candidate->metadata = std::make_unique<memory_metadata::Owner>();
  auto metadata = candidate->metadata->restore({std::move(admitted.memory_metadata), memory_metadata::Projection::detached_retired});
  result.metadata_failure = metadata.code;
  if(metadata.code != memory_metadata::Code::ok) {
    result.metadata_field = std::move(metadata.field);
    result.code = ColdRestoreCode::memory_metadata;
    return result;
  }
  candidate->references = read_packed_recovery_references(admitted.history);
  auto const& references = candidate->references; // local synchronous borrow
  if(!references.outcome || references.count != admitted.history_count) {
    result.code = ColdRestoreCode::reference_inventory;
    result.history_failure = references.outcome ? TableOutcome{TableCode::invalid, "cold reference count mismatch"} : references.outcome;
    return result;
  }
  // Do not discard legacy metadata or silently coerce it differently from
  // the explicit portable migration contract.
  if(references.legacy) {
    result.code = ColdRestoreCode::legacy_reference;
    return result;
  }
  for(auto const& shape : references.replay_shapes)
    if(std::ranges::find(input.replay_shapes, shape) == input.replay_shapes.end()) {
      result.code = ColdRestoreCode::replay_identity;
      return result;
    }

  candidate->records = std::make_unique<TurnTable>();
  bool had_root = !admitted.history_root.empty();
  auto history =
      prepare_detached_checkpoint_packed(*candidate->records, std::move(admitted.history), std::move(input.repair_root), std::move(admitted.history_root));
  result.history_failure = history.records.outcome;
  result.code = ColdRestoreCode::history;
  if(!history.records.outcome) return result;
  if(history.records.tokens.size() != admitted.history_count || bool(history.stamp) != had_root ||
     bool(history.records.summary) != !history.records.summary_turn.empty()) {
    result.history_failure = {TableCode::invalid, "incomplete cold history receipt"};
    return result;
  }
  // Publishing a detached table is not publication into the live graph.
  result.history_failure = candidate->records->publish(history.records.ticket);
  if(!result.history_failure) return result;
  candidate->conversation_turns = std::move(history.records.conversation_turns);

  result.code = ColdRestoreCode::cut;
  if(history.stamp) {
    candidate->cut = std::make_unique<CutAuthority>(std::move(*history.stamp));
  } else {
    // Explicit old-payload migration: derive the closed prefix from the
    // restored physical table. Use the existing generated promotion relation.
    result.code = ColdRestoreCode::cut_identity;
    auto incarnation = random_identity("inc-");
    auto cut_id = random_identity("cut-");
    if(!incarnation || !cut_id) return result;
    OwnerStamp initial{std::move(*incarnation), std::move(*cut_id)};
    candidate->cut = std::make_unique<CutAuthority>(initial);
    auto position = candidate->records->promotable({}, false);
    if(!position.outcome) {
      result.code = ColdRestoreCode::history;
      result.history_failure = position.outcome;
      return result;
    }
    if(position.position != SubmissionPosition{}) {
      auto promoted_id = random_identity("cut-");
      if(!promoted_id) return result;
      result.code = ColdRestoreCode::cut;
      auto next = OwnerStamp{initial.incarnation, std::move(*promoted_id), position.position.whole, position.position.intra, 1, 0};
      auto prepared = candidate->cut->prepare(Change::promote, initial, std::move(next));
      result.cut_failure = prepared.status;
      if(prepared.status != Status::ok) return result;
      result.cut_failure = candidate->cut->publish(prepared.ticket).status;
      if(result.cut_failure != Status::ok) return result;
    }
  }
  result.code = ColdRestoreCode::cut;
  auto cut = candidate->cut->read();
  result.cut_failure = cut.status;
  if(cut.status != Status::ok || !cut.stamp) return result;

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
