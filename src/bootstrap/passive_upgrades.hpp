#pragma once
#include "passive_roster.hpp"
#include "passive_execution_clock.hpp"
namespace pal::native_v1::bootstrap {
struct PassiveUpgrade {
  persistence::manifest::Module module;
  persistence::Json (*empty_payload)();
  bool may_retire_empty;
};
inline auto passive_upgrades() {
  return std::array{PassiveUpgrade{checklist_declaration(), checklist::checkpoint::empty_payload, true},
                    PassiveUpgrade{execution_declaration(), [] { return execution_clock::encode({}, {}); }, false}};
}
}
