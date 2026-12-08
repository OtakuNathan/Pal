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
  [[nodiscard]] ProviderSelectionReceipt adopt(ProviderSelection value) {
    if(!on_owner()) return {ModuleCode::foreign_owner, {}};
    if(!value.if_default || (selected_ == "null_l3" && value.id != "null_l3")) selected_ = std::move(value.id);
    return selection();
  }
};
using ResidentL3Directory = L3Directory<true>;
using SerializedL3Directory = L3Directory<false>;
}
