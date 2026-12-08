#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#define SM_DEF "module_name_relation.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::kernel {
using ModuleNameRelation = jacquard::ModuleNameRelation;
enum class ModuleCode { ok, duplicate, invalid, exhausted, foreign_owner };
struct ModuleEntry {
  std::string id;
  std::uint64_t ticket = 0, payload = 0;
};
struct ModuleClaim {
  std::string id;
  std::uint64_t payload = 0;
};
struct ModuleRelease {
  std::string id;
  std::uint64_t ticket = 0;
};
struct ModuleReceipt {
  ModuleCode code = ModuleCode::ok;
  std::uint64_t ticket = 0, payload = 0;
};
struct ModuleView {
  ModuleCode code = ModuleCode::ok;
  std::vector<ModuleEntry> rows;
};
inline std::optional<ModuleNameRelation::State> module_name_target(ModuleNameRelation::State relation, ModuleNameRelation::Event event) noexcept {
  auto edges = ModuleNameRelation::edges();
  for(std::size_t i = 0; i < ModuleNameRelation::kNumEdges; ++i)
    if(edges[i].from == relation && edges[i].event == event) return edges[i].to;
  return {};
}

// A small resident roster owns ordered membership and exact generation
// identity. Payload tokens identify detached language adapter bindings, never
// executable callbacks or external permissions.
template <bool resident_affine> class ModuleRoster final {
  using S = ModuleNameRelation::State;
  using E = ModuleNameRelation::Event;
  const std::thread::id owner_ = std::this_thread::get_id();
  std::uint64_t next_ = 1;
  std::vector<ModuleEntry> rows_;

  [[nodiscard]] bool on_owner() const noexcept {
    if constexpr(resident_affine) return std::this_thread::get_id() == owner_;
    return true;
  }

public:
  ModuleRoster() = default;
  ModuleRoster(ModuleRoster const&) = delete;
  ModuleRoster& operator=(ModuleRoster const&) = delete;
  [[nodiscard]] ModuleReceipt claim(ModuleClaim value) {
    if(!on_owner()) return {ModuleCode::foreign_owner};
    if(value.id.empty() || value.id.find('\0') != value.id.npos || !value.payload) return {ModuleCode::invalid};
    auto at = std::ranges::find(rows_, value.id, &ModuleEntry::id);
    auto relation = at == rows_.end() ? S::Vacant : S::Other;
    if(module_name_target(relation, E::Claim) != S::Self)
      return at == rows_.end() ? ModuleReceipt{ModuleCode::invalid} : ModuleReceipt{ModuleCode::duplicate, at->ticket, at->payload};
    if(std::ranges::find(rows_, value.payload, &ModuleEntry::payload) != rows_.end()) return {ModuleCode::invalid};
    if(next_ == std::numeric_limits<std::uint64_t>::max()) return {ModuleCode::exhausted};
    auto ticket = next_++;
    rows_.push_back({std::move(value.id), ticket, value.payload});
    return {ModuleCode::ok, ticket, value.payload};
  }
  [[nodiscard]] ModuleReceipt release(ModuleRelease value) {
    if(!on_owner()) return {ModuleCode::foreign_owner};
    auto at = std::ranges::find(rows_, value.id, &ModuleEntry::id);
    auto relation = at == rows_.end() ? S::Vacant : at->ticket == value.ticket ? S::Self : S::Other;
    auto target = module_name_target(relation, E::Release);
    if(!target) return {ModuleCode::invalid};
    if(relation != S::Self || *target != S::Vacant) return {};
    auto result = ModuleReceipt{ModuleCode::ok, at->ticket, at->payload};
    rows_.erase(at);
    return result;
  }
  [[nodiscard]] ModuleReceipt lookup(std::string id) const {
    if(!on_owner()) return {ModuleCode::foreign_owner};
    auto at = std::ranges::find(rows_, id, &ModuleEntry::id);
    return at == rows_.end() ? ModuleReceipt{} : ModuleReceipt{ModuleCode::ok, at->ticket, at->payload};
  }
  [[nodiscard]] ModuleView read() const {
    if(!on_owner()) return {ModuleCode::foreign_owner};
    return {ModuleCode::ok, rows_};
  }
};

using ResidentModuleRoster = ModuleRoster<true>;
using SerializedModuleRoster = ModuleRoster<false>;
}
