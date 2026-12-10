#pragma once
#include "../config/plugin_roster.hpp"

namespace pal::native_v1::bootstrap {
// Human-only inventory. The immutable startup declaration observation is
// not a claim that a language plugin was loaded. A live native binding
// names an actual supported facet, not a whole-plugin activation receipt.
enum class PluginFacet { checklist_state, cache_control, memory_review };
struct PluginBinding {
  std::string plugin, version, module;
  PluginFacet facet;
  std::string provider{};
  std::uint64_t mount{};
  bool selected{};
};
struct PluginInventoryReceipt {
  config::plugins::Roster declarations;
  std::vector<PluginBinding> bindings;
};
}
