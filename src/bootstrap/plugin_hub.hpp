#include "../include/pal_native/transfer.hpp"
#include "pal_native/read_range.hpp"
#pragma once
#include "physical_language_image.hpp"
#include "native_tool_execution.hpp"
#include "../config/plugin_roster.hpp"
#include <algorithm>
#include <set>
#include <span>

namespace pal::native_v1::bootstrap {
// One installed roster per resident. Declarations authorize discovery only.
// Review requests resolve against the currently published role provider.
class PluginHub final {
  ToolServiceProviders tool_services_;
  std::vector<std::string> default_disabled_tool_plugins_;
  std::optional<ToolServiceProviders::Candidate> maintenance_;
  std::string role_provider_, maintenance_dependency_;
  bool conflicting_review_{}, conflicting_store_{};

public:
  PluginHub() = default;
  PluginHub(PluginHub const&) = delete;
  PluginHub& operator=(PluginHub const&) = delete;
  void discover(config::plugins::Roster const* roster) {
    for(auto row = roster->rows.begin(); row != roster->rows.end(); ++row) {
      auto const* m = &row->manifest;
      if(!m->enabled_default) default_disabled_tool_plugins_.push_back(m->id);
      if(m->source == config::plugins::Source::third_party && !row->removal_pending && m->id == m->module && m->requires_plugins.empty() && !m->native_memory &&
         m->channel_types.empty() && m->requires_ports == std::vector<std::string>{"execution:extensions", "core:control"}) {
        tool_services_.candidates.push_back({m->id, m->version, row->enabled, {}, false, false, true});
        continue;
      }
      // Declaration eligibility only. The language host independently requires
      // an explicit local binding before importing a community observer.
      if(m->source == config::plugins::Source::third_party && !row->removal_pending && m->id == m->module && !m->native_memory && m->channel_types.empty() &&
         (m->requires_ports.empty() || ((m->requires_ports == std::vector<std::string>{"emotion:emotion"} ||
                                         m->requires_ports == std::vector<std::string>{"channel:channel", "emotion:emotion"}) &&
                                        std::ranges::find(m->requires_plugins, "emotion") != m->requires_plugins.end()))) {
        tool_services_.candidates.push_back({m->id, m->version, row->enabled, m->requires_plugins, false, true});
        continue;
      }
      if(row->removal_pending || m->source != config::plugins::Source::first_party || !m->channel_types.empty() || m->native_memory) continue;
      if(m->offers("workflows.background.v1") && m->id == m->module && m->requires_plugins.empty() &&
         m->requires_ports == std::vector<std::string>{"core:control"}) {
        // The review and model authority ports have a unique owner. They do
        // not select the producer of ordinary notices or tool observations.
        if(!role_provider_.empty()) {
          conflicting_review_ = true;
          continue;
        }
        role_provider_.assign(m->id);
        tool_services_.candidates.push_back({m->id, m->version, row->enabled, {}, true, false, false, true});
        continue;
      }
      if(m->offers("memory.maintenance.v1") && m->requires_plugins.size() == 1 &&
         m->requires_ports == std::vector<std::string>{"core:control", "memory:memory", "llm:llm",
                                                       "l3." + m->requires_plugins.front() + ":provider:" + m->requires_plugins.front()}) {
        if(maintenance_) {
          conflicting_store_ = true;
          continue;
        }
        maintenance_dependency_.assign(m->requires_plugins.front());
        maintenance_.emplace(ToolServiceProviders::Candidate{m->id, m->version, row->enabled, {}, true, false, false, false, true});
        continue;
      }
      if(!m->ordinary_service()) continue;
      tool_services_.candidates.push_back({m->id, m->version, row->enabled, m->requires_plugins, !m->requires_ports.empty()});
    }
    // The roster already validated cycles and produced a dependency-first order.
    auto order = std::span<const std::string>(roster->dependency_order);
    std::ranges::sort(
        tool_services_.candidates,
        [order](std::string_view lhs, std::string_view rhs) { return std::ranges::find(order, lhs) < std::ranges::find(order, rhs); },
        &ToolServiceProviders::Candidate::id);
  }
  bool unambiguous() const noexcept { return !conflicting_review_ && !conflicting_store_; }
  std::optional<std::string> bind_maintenance(std::string_view provider) {
    if(!maintenance_ || maintenance_dependency_ != provider) return {};
    auto id = maintenance_->id;
    tool_services_.candidates.push_back(std::exchange(maintenance_, {}).value());
    return id;
  }
  ToolFacetMount prepare(NativeToolHostOptions* tool_options) {
    lease::access::make_rw(tool_options->default_disabled_tool_plugins).assign(std::exchange(default_disabled_tool_plugins_, {}));
    std::set<std::string> available;
    for(auto candidate = tool_services_.candidates.begin(); candidate != tool_services_.candidates.end(); ++candidate) {
      tool_options->installed_tool_plugins.push_back(candidate->id);
      if(candidate->execution_extension) tool_options->execution_extensions.push_back(candidate->id);
      if(candidate->community_observer || candidate->execution_extension) tool_options->community_versions.emplace(candidate->id, candidate->version);
      if(!candidate->enabled) tool_options->disabled_tool_plugins.push_back(candidate->id);
      tool_options->tool_dependencies.emplace(candidate->id, candidate->dependencies);
      // The adapter gets mount permission only. Keep the actual setting
      // separate so a suspended dependent can be restored automatically.
      candidate->enabled = candidate->enabled && read_range::all(candidate->dependencies.begin(), candidate->dependencies.end(),
                                                                 [available = &available](std::string const* id) { return available->contains(*id); });
      if(candidate->enabled) available.insert(candidate->id);
    }
    return {role_provider_.empty() ? std::string{} : "pal.plugins_builtin." + role_provider_ + ".native_tools", std::exchange(tool_services_, {}),
            tool_options->channel_plugins.providers};
  }
  port::Owner<ReviewSourceOperation> review_source(LanguagePortFactory* ports, std::string root) const noexcept {
    return !role_provider_.empty() ? ports->create_workflow_review_source(transfer::move(root)) : nullptr;
  }
};
}
