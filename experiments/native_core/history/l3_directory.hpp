#pragma once
#include "../kernel/module_roster.hpp"
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace pal::native_v1::memory {
using kernel::ModuleClaim;
using kernel::ModuleCode;
using kernel::ModuleReceipt;
using kernel::ModuleRelease;
using kernel::ModuleView;
struct ProviderSelection {
  std::string id;
  bool if_default = false;
};
struct ProviderSelectionReceipt {
  ModuleCode code = ModuleCode::ok;
  std::string id;
};

struct CommittedGenerationFacts {
  std::string provider, generation, catalog_provider, catalog_generation;
};
struct BoundGenerationFacts {
  std::string provider, generation, repository_generation;
  bool backend_ready;
};
struct GenerationDecision {
  ModuleCode code = ModuleCode::ok;
  bool ready = false;
};
// Catalog identity is a scoped value, separate from the shared selected
// provider. Borrowed contexts keep the same legacy per-service path scope.
enum class CatalogCode { ok, invalid, conflict, foreign_owner };
struct CatalogPath {
  std::string bytes;
  bool record = false;
};
struct CatalogReceipt {
  CatalogCode code;
};
template <bool affine> class L3CatalogIdentity final {
  const std::thread::id thread_ = std::this_thread::get_id();
  std::optional<std::string> path_;

public:
  [[nodiscard]] CatalogReceipt observe(CatalogPath value) {
    if constexpr(affine)
      if(std::this_thread::get_id() != thread_) return {CatalogCode::foreign_owner};
    if(value.bytes.empty() || value.bytes.find('\0') != value.bytes.npos) return {CatalogCode::invalid};
    if(path_ && *path_ != value.bytes) return {CatalogCode::conflict};
    if(value.record && !path_) path_ = std::move(value.bytes);
    return {CatalogCode::ok};
  }
};
using ResidentL3CatalogIdentity = L3CatalogIdentity<true>;
using SerializedL3CatalogIdentity = L3CatalogIdentity<false>;

inline bool valid_provider_id(std::string_view id) noexcept {
  auto first = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; };
  if(id.empty() || !first(id.front())) return false;
  for(auto c : id)
    if(!first(c) && c != '-' && c != '.') return false;
  return true;
}

// Provider membership uses the same generated vacant/self/other ownership
// relation as module names, not a second transition graph. Selection is a
// value independent of membership: a committed provider may be temporarily
// absent; reads must not fall back to an unrelated provider.
template <bool affine> class L3Directory final {
  const std::thread::id thread_ = std::this_thread::get_id();
  kernel::ModuleRoster<affine> roster_;
  std::string selected_ = "null_l3";
  [[nodiscard]] bool on_owner() const noexcept {
    if constexpr(affine) return std::this_thread::get_id() == thread_;
    return true;
  }

public:
  [[nodiscard]] ModuleReceipt validate(std::string id) const {
    if(!on_owner()) return {ModuleCode::foreign_owner};
    if(!valid_provider_id(id)) return {ModuleCode::invalid};
    auto current = roster_.lookup(std::move(id));
    if(current.code != ModuleCode::ok) return current;
    if(kernel::module_name_target(current.ticket ? kernel::ModuleNameRelation::State::Other : kernel::ModuleNameRelation::State::Vacant,
                                  kernel::ModuleNameRelation::Event::Claim) != kernel::ModuleNameRelation::State::Self)
      current.code = ModuleCode::duplicate;
    return current;
  }
  [[nodiscard]] ModuleReceipt claim(ModuleClaim value) {
    if(!on_owner()) return {ModuleCode::foreign_owner};
    if(!valid_provider_id(value.id)) return {ModuleCode::invalid};
    return roster_.claim(std::move(value));
  }
  [[nodiscard]] ModuleReceipt release(ModuleRelease value) { return roster_.release(std::move(value)); }
  [[nodiscard]] ModuleReceipt lookup(std::string id) const { return roster_.lookup(std::move(id)); }
  [[nodiscard]] ModuleView read() const { return roster_.read(); }
  [[nodiscard]] ProviderSelectionReceipt selection() const {
    if(!on_owner()) return {ModuleCode::foreign_owner, {}};
    return {ModuleCode::ok, selected_};
  }
  [[nodiscard]] GenerationDecision committed(CommittedGenerationFacts value) const {
    if(!on_owner()) return {ModuleCode::foreign_owner};
    return {ModuleCode::ok, value.provider == value.catalog_provider && value.generation == value.catalog_generation};
  }
  [[nodiscard]] GenerationDecision bound(BoundGenerationFacts value) const {
    if(!on_owner()) return {ModuleCode::foreign_owner};
    return {ModuleCode::ok, value.generation == value.repository_generation && value.backend_ready && selected_ == value.provider};
  }
  [[nodiscard]] ProviderSelectionReceipt adopt(ProviderSelection value) {
    if(!on_owner()) return {ModuleCode::foreign_owner, {}};
    if(!value.if_default || (selected_ == "null_l3" && value.id != "null_l3")) selected_ = std::move(value.id);
    return selection();
  }
};
using ResidentL3Directory = L3Directory<true>;
using SerializedL3Directory = L3Directory<false>;
}
