#pragma once
#include "installed_plugin_registry.hpp"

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
struct PluginInventoryFailure {
    InstalledLanguageFailure evidence;
};
struct PluginInventoryReceipt {
    config::plugins::Roster declarations;
    std::vector<PluginBinding> bindings;
    std::optional<config::plugins::Roster> current{};
};
}
