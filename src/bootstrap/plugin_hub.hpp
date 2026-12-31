#include "../include/pal_native/transfer.hpp"
#include "pal_native/read_range.hpp"
#pragma once
#include "physical_language_image.hpp"
#include "workflow_review.hpp"
#include "native_tool_execution.hpp"
#include "../plugins/device_declaration.hpp"
#include <algorithm>
#include "../config/plugin_issue.hpp"
#include "pal_native/stdio_line.hpp"
#include <set>
#include <span>

namespace pal::native_v1::bootstrap {
// One installed roster per resident. Declarations authorize discovery only.
// Review requests resolve against the currently published role provider.
class PluginHub final {
  ToolServiceProviders tool_services_;
  std::set<std::string> unavailable_channels_;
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
      if(row->removal_pending) continue;
      auto service = plugins::device_service(lease::access::make_ro(*m));
      if(!service) continue;
      using enum plugins::DeviceService;
      if(*service == replacement || *service == observer) {
        tool_services_.candidates.push_back({m->id, m->version, row->enabled, m->requires_plugins, false, *service == observer, *service == replacement});
        continue;
      }
      if(*service == workflow) {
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
      if(*service == maintenance) {
        if(maintenance_) {
          conflicting_store_ = true;
          continue;
        }
        maintenance_dependency_.assign(m->requires_plugins.front());
        maintenance_.emplace(ToolServiceProviders::Candidate{m->id, m->version, row->enabled, {}, true, false, false, false, true});
        continue;
      }
      tool_services_.candidates.push_back({m->id, m->version, row->enabled, m->requires_plugins, !m->requires_ports.empty()});
    }
    if(conflicting_review_) {
      stdio::line(stderr, {"plugin hub: ambiguous workflow authority, withholding all claimants"});
      auto pos = std::ranges::find(tool_services_.candidates, role_provider_, &ToolServiceProviders::Candidate::id);
      if(pos != tool_services_.candidates.end()) tool_services_.candidates.erase(pos);
      role_provider_.clear();
    }
    if(conflicting_store_) {
      stdio::line(stderr, {"plugin hub: ambiguous maintenance authority, withholding all claimants"});
      maintenance_.reset();
    }
    for(auto i = roster->issues.cbegin(); i != roster->issues.cend(); ++i) {
      auto diagnostic = config::plugins::issue_json(&*i).dump();
      stdio::line(stderr, {"plugin hub: ", diagnostic.c_str()});
      constexpr std::string_view prefix = "plugins/community/";
      if(i->channel) {
        constexpr std::string_view physical = "channel/providers/";
        if(i->location.starts_with(physical)) {
          auto id = i->location.substr(physical.size());
          if(!id.empty() && id != "." && id != ".." && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == id.npos)
            unavailable_channels_.insert(transfer::move(id));
        }
        continue;
      }
      if(!i->location.starts_with(prefix)) continue;
      auto id = i->location.substr(prefix.size());
      if(id.empty() || id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != id.npos ||
         std::ranges::find(roster->rows, id, &config::plugins::RosterRow::identity) != roster->rows.end())
        continue;
      tool_services_.candidates.push_back({.id = transfer::move(id), .version = {}, .community_observer = true, .unidentified = true});
    }
    // The roster already validated cycles and produced a dependency-first order.
    auto order = std::span<const std::string>(roster->dependency_order);
    std::ranges::sort(
        tool_services_.candidates,
        [order](std::string_view lhs, std::string_view rhs) { return std::ranges::find(order, lhs) < std::ranges::find(order, rhs); },
        &ToolServiceProviders::Candidate::id);
  }
  void register_channels(ChannelPluginPort* channels, ExternalChannelFactory* factory, std::span<const channel::ExternalChannelDeclaration> bindings) {
    channels->unavailable.merge(unavailable_channels_);
    for(auto binding = bindings.begin(); binding != bindings.end(); ++binding) {
      auto const* kinds = &factory->kinds;
      auto adapter = std::ranges::find(*kinds, binding->kind, &channel::ExternalChannelKind::kind);
      if(adapter == kinds->end() || adapter->provider != binding->provider || adapter->module != "pal.channel.native_installed_provider" ||
         channels->providers.contains(binding->provider))
        continue;
      ChannelProvider provider{binding->version, binding->enabled};
      if(binding->enabled && factory->validate) {
        if(auto problem = factory->validate(*adapter)) {
          provider.load_error.assign(*problem);
          factory->refused.emplace(binding->provider, *problem);
        }
      }
      channels->providers.emplace(binding->provider, transfer::move(provider));
    }
  }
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
      candidate->installed_manifest = true;
      tool_options->installed_tool_plugins.push_back(candidate->id);
      if(candidate->execution_extension) tool_options->execution_extensions.push_back(candidate->id);
      if(candidate->community_observer || candidate->execution_extension) tool_options->community_versions.emplace(candidate->id, candidate->version);
      if(!candidate->enabled) tool_options->disabled_tool_plugins.push_back(candidate->id);
      tool_options->tool_dependencies.emplace(candidate->id, candidate->dependencies);
      // The adapter gets mount permission only. Keep the actual setting
      // separate so a suspended dependent can be restored automatically.
      candidate->enabled = candidate->enabled && read_range::all(candidate->dependencies.begin(), candidate->dependencies.end(),
                                                                 [available = &available](std::string const* id) { return available->contains(*id); });
      if(candidate->enabled && !candidate->unidentified) available.insert(candidate->id);
    }
    return {role_provider_.empty() ? std::string{} : "pal.plugins_builtin." + role_provider_ + ".native_tools", std::exchange(tool_services_, {}),
            tool_options->channel_plugins.providers};
  }
  WorkflowReview review_source(LanguagePortFactory* ports, std::string root) const noexcept {
    if(role_provider_.empty() || conflicting_review_) return {};
    return {role_provider_, ports ? ports->create_workflow_review_source(transfer::move(root)) : nullptr};
  }
};
}
