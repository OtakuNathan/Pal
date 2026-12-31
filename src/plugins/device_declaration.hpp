#pragma once
#include "../config/plugin_roster.hpp"
#include <pal_observer_v1.hpp>
#include <algorithm>
#include <span>
#include <initializer_list>
#include <lease/lease.hpp>

namespace pal::native_v1::plugins {
// Cold eligibility only. A manifest cannot grant itself a route, a process,
// approval authority, or a peer link. The attachment checks its host grants.
enum class DeviceService { ordinary, observer, replacement, workflow, maintenance };
using ReadManifest = lease::access::shared_access<config::plugins::ManifestFacts const>;

inline std::optional<DeviceService> device_service(ReadManifest manifest) {
  using enum DeviceService;
  if(manifest->native_memory || !manifest->channel_types.empty()) return {};
  if(manifest->ordinary_service()) return ordinary;
  if(manifest->interfaces.size() > 1) return {};
  const auto ports = std::span<const std::string>(manifest->requires_ports);
  auto matches = [ports](std::initializer_list<std::string_view> expected) { return std::ranges::is_permutation(ports, expected); };
  const bool own_module = manifest->id == manifest->module;
  if(manifest->source == config::plugins::Source::first_party) {
    if(manifest->offers("workflows.background.v1") && own_module && manifest->requires_plugins.empty() && matches({"core:control"})) return workflow;
    if(manifest->offers("memory.maintenance.v1") && manifest->requires_plugins.size() == 1) {
      auto port = "l3." + manifest->requires_plugins.front() + ":provider:" + manifest->requires_plugins.front();
      if(matches({"core:control", "memory:memory", "llm:llm", port})) return maintenance;
    }
    return {};
  }
  if(!own_module) return {};
  // Packages predating [device] used required ports alone. A present
  // interface is binding: never reinterpret an unknown or mismatched one.
  const bool legacy = manifest->interfaces.empty();
  if(matches({"execution:extensions", "core:control"}) && manifest->requires_plugins.empty() && (legacy || manifest->offers("execution.v1")))
    return replacement;
  if((legacy || manifest->offers(plugins::observer::interface_id)) && plugins::observer::admits(ports, manifest->requires_plugins)) return observer;
  return {};
}
}
