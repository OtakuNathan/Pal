#pragma once
#include "../persistence/journal.hpp"
#include "pal_native/prompt_ir.hpp"
#include <array>
#include <map>
#include <openssl/sha.h>

namespace pal::native_v1::bootstrap {
// Detached history facts, never a path-access or file-operation request.
struct SnapshotHistoryRecord {
  std::string turn;
  std::uint64_t token;
  std::vector<ir::SnapshotRef> references;
};
struct SnapshotRecoveryFacts {
  std::string root;
  std::uint64_t table;
  std::vector<ir::SnapshotRef> original;
  std::vector<SnapshotHistoryRecord> history;
};
inline bool same_snapshot_content(ir::SnapshotRef const& a, ir::SnapshotRef const& b) noexcept {
  return a.snapshot_id == b.snapshot_id && a.path == b.path && a.digest == b.digest && a.size_bytes == b.size_bytes;
}
inline persistence::Json snapshot_row(ir::SnapshotRef const& ref) {
  return {{"snapshot_id", ref.snapshot_id},       {"path", ref.path},        {"digest", ref.digest}, {"size_bytes", ref.size_bytes},
          {"origin_call_id", ref.origin_call_id}, {"coverage", ref.coverage}};
}
using SnapshotInventory = std::map<std::string, ir::SnapshotRef, std::less<>>;
struct SnapshotCustodyFacts {
  std::uint64_t table{};
  std::map<std::string, std::uint64_t, std::less<>> turns;
  SnapshotInventory references;
};
class PassiveCheckpointModules;
// Proof is minted only after the recovered Execution ledger acquired
// the exact history owners. It binds the captured Execution contribution
// to the current checkpoint's reference inventory; not to file access.
class SnapshotCustodyProof final {
  SnapshotCustodyFacts history_;
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest_;
  SnapshotCustodyProof(SnapshotCustodyFacts history, std::array<unsigned char, SHA256_DIGEST_LENGTH> digest) : history_(std::move(history)), digest_(digest) {}
  friend class PassiveCheckpointModules;

public:
  template <class Keys>
  [[nodiscard]] bool matches(ir::Json const& rows, std::vector<persistence::ModuleContribution> const& values, std::uint64_t table, Keys const& keys) const {
    if(!table || table != history_.table || !rows.is_array()) return false;
    std::size_t matched = 0;
    for(auto const& key : keys) {
      auto found = history_.turns.find(key.id);
      if(found == history_.turns.end()) continue;
      if(found->second != key.token) return false;
      ++matched;
    }
    if(matched != history_.turns.size()) return false;
    // One physical snapshot can be retained by multiple historical turns.
    // Coverage/origin are descriptive and remain in their original records;
    // custody is the exact immutable content identity used by the Ledger.
    SnapshotInventory actual;
    for(auto const& row : rows) {
      auto decoded = ir::decode_snapshot_reference(row);
      auto* ref = std::get_if<ir::SnapshotRef>(&decoded);
      if(!ref) return false;
      auto [found, inserted] = actual.emplace(ref->snapshot_id, *ref);
      if(!inserted && !same_snapshot_content(found->second, *ref)) return false;
    }
    if(actual.size() != history_.references.size()) return false;
    for(auto const& [id, ref] : actual) {
      auto found = history_.references.find(id);
      if(found == history_.references.end() || !same_snapshot_content(ref, found->second)) return false;
    }
    bool found = false;
    for(auto const& value : values) {
      if(value.module_id != "execution") continue;
      if(found || value.schema_version != "2") return false;
      std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
      if(!SHA256(value.payload.bytes.data(), value.payload.bytes.size(), digest.data()) || digest != digest_) return false;
      found = true;
    }
    return found;
  }
};
}
