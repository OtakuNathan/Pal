#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "review_provider.hpp"
#include "installed_plugin_registry.hpp"
#include <map>
#include <pal_native/stdio_line.hpp>
#include <algorithm>

namespace pal::native_v1::bootstrap {
using ReviewDeclarations = std::variant<std::vector<ReviewProviderRegistration>, InstalledLanguageFailure>;
inline constexpr std::size_t installed_review_limit = 64;

// Cold and explicit live admission consume the same desired declaration
// projection. No imports and no physical effect in this read contract.
inline ReviewDeclarations review_declarations(config::plugins::Roster const* roster) {
  std::vector<ReviewProviderRegistration> result;
  std::map<std::string, unsigned> providers, modules;
  for(auto row = roster->rows.cbegin(); row != roster->rows.cend(); ++row) {
    if(!row->enabled || row->removal_pending || !row->manifest.native_memory) continue;
    ++providers[row->manifest.native_memory->provider];
    ++modules[row->manifest.native_memory->module];
  }
  for(auto row = roster->rows.cbegin(); row != roster->rows.cend(); ++row) {
    if(!row->enabled || row->removal_pending || !row->manifest.native_memory) continue;
    auto declaration = *row->manifest.native_memory;
    if(!row->manifest.requires_plugins.empty() ||
       std::ranges::any_of(row->manifest.requires_ports, [](std::string_view port) { return port != "memory:memory"; }) ||
       result.size() >= installed_review_limit || providers.at(declaration.provider) != 1 || modules.at(declaration.module) != 1) {
      stdio::line(stderr, {"plugin ", row->manifest.id.c_str(), " review declaration unavailable: incompatible, ambiguous or over capacity"});
      continue;
    }
    result.push_back(
        {std::exchange(declaration.provider, {}), std::exchange(declaration.module, {}), declaration.index_refresh, row->manifest.id, row->manifest.version});
  }
  return result;
}
// Memory attachment consumes the same exact read-only declaration
// observation as the human inventory owner.
inline ReviewDeclarations observe_installed_review_registry(std::string root) {
  auto observed = observe_installed_plugin_registry(transfer::move(root));
  if(auto* failure = std::get_if<InstalledLanguageFailure>(&observed)) return *failure;
  return review_declarations(&(std::get<config::plugins::Roster>(observed)));
}
}
