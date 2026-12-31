#pragma once
#include "../checklist/checkpoint.hpp"
#include <array>
namespace pal::native_v1::bootstrap {
// The supported built-in passive module schemas. Actual installed
// composition selects the desired roster separately from these facts.
inline persistence::manifest::Module memory_declaration() { return {"memory", "6", {"1", "2", "3", "4", "5", "6"}, 100}; }
inline persistence::manifest::Module checklist_declaration() { return checklist::checkpoint::declaration(); }
inline persistence::manifest::Module execution_declaration() { return {"execution", "2", {"2"}, 200}; }
inline std::vector<persistence::manifest::Module> installed_passive_roster() {
  return {memory_declaration(), checklist_declaration(), execution_declaration()};
}
inline std::vector<persistence::manifest::Module> declared_passive_roster(bool checklist) {
  if(checklist) return installed_passive_roster();
  return {memory_declaration(), execution_declaration()};
}

// These are the only legacy sets whose fingerprints may be authenticated.
// The disk never chooses the set of owners or their migration functions.
inline auto passive_predecessors() {
  using Modules = std::vector<persistence::manifest::Module>;
  return std::array<Modules, 4>{Modules{memory_declaration()}, declared_passive_roster(false), Modules{memory_declaration(), checklist_declaration()},
                                installed_passive_roster()};
}
}
