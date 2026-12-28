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
// Task-backed review becomes available after the event owner publishes.
class PluginHub final {
    ToolServiceProviders tool_services_;
    std::vector<std::string> default_disabled_tool_plugins_;
    std::optional<bool> dreaming_enabled_;
    std::string task_owner_;
    bool task_attached_{};

  public:
    PluginHub() = default;
    PluginHub(PluginHub const&) = delete;
    PluginHub& operator=(PluginHub const&) = delete;
    void discover(config::plugins::Roster const* roster) {
        for (auto row = roster->rows.begin(); row != roster->rows.end(); ++row) {
            auto const* m = &row->manifest;
            if (!m->enabled_default)
                default_disabled_tool_plugins_.push_back(m->id);
            if (m->source == config::plugins::Source::third_party && !row->removal_pending &&
                m->id == m->module && m->requires_plugins.empty() && !m->native_memory &&
                m->channel_types.empty() &&
                m->requires_ports ==
                    std::vector<std::string>{"execution:extensions", "core:control"}) {
                tool_services_.candidates.push_back(
                    {m->id, m->version, row->enabled, {}, false, false, true});
                continue;
            }
            // Declaration eligibility only. The language host independently requires
            // an explicit local binding before importing a community observer.
            if (m->source == config::plugins::Source::third_party && !row->removal_pending &&
                m->id == m->module && !m->native_memory && m->channel_types.empty() &&
                (m->requires_ports.empty() ||
                 ((m->requires_ports == std::vector<std::string>{"emotion:emotion"} ||
                   m->requires_ports ==
                       std::vector<std::string>{"channel:channel", "emotion:emotion"}) &&
                  std::ranges::find(m->requires_plugins, "emotion") !=
                      m->requires_plugins.end()))) {
                tool_services_.candidates.push_back(
                    {m->id, m->version, row->enabled, m->requires_plugins, false, true});
                continue;
            }
            if (!row->removal_pending && m->source == config::plugins::Source::first_party &&
                m->id == "bunshin" && m->module == "bunshin" && m->version == "0.1.0" &&
                m->requires_plugins.empty() &&
                m->requires_ports == std::vector<std::string>{"core:control"} &&
                m->channel_types.empty() && !m->native_memory) {
                task_owner_.assign(m->id);
                tool_services_.candidates.push_back({m->id, m->version, row->enabled, {}, true});
                continue;
            }
            if (!row->removal_pending && m->source == config::plugins::Source::first_party &&
                m->id == "dreaming" && m->module == "memory.dreaming" && m->version == "1.0.0" &&
                m->requires_plugins == std::vector<std::string>{"sqlite_vec_l3"} &&
                m->requires_ports ==
                    std::vector<std::string>{"core:control", "memory:memory", "llm:llm",
                                             "l3.sqlite_vec_l3:provider:sqlite_vec_l3"} &&
                m->channel_types.empty() && !m->native_memory) {
                dreaming_enabled_.emplace(row->enabled);
                continue;
            }
            if (m->id == "dreaming" || row->removal_pending ||
                m->source != config::plugins::Source::first_party || m->id != m->module ||
                (!m->requires_ports.empty() &&
                 m->requires_ports != std::vector<std::string>{"core:control"}) ||
                !m->channel_types.empty() || m->native_memory)
                continue;
            tool_services_.candidates.push_back(
                {m->id, m->version, row->enabled, m->requires_plugins, !m->requires_ports.empty()});
        }
        // The roster already validated cycles and produced a dependency-first order.
        auto order = std::span<const std::string>(roster->dependency_order);
        std::ranges::sort(
            tool_services_.candidates,
            [order](std::string_view lhs, std::string_view rhs) {
                return std::ranges::find(order, lhs) < std::ranges::find(order, rhs);
            },
            &ToolServiceProviders::Candidate::id);
    }
    bool has_dreaming() const noexcept {
        return dreaming_enabled_.has_value();
    }
    void bind_dreaming() {
        if (dreaming_enabled_)
            tool_services_.candidates.push_back(
                {"dreaming", "1.0.0", *dreaming_enabled_, {}, true});
    }
    ToolFacetMount prepare(NativeToolHostOptions* tool_options) {
        lease::access::make_rw(tool_options->default_disabled_tool_plugins)
            .assign(std::exchange(default_disabled_tool_plugins_, {}));
        std::set<std::string> available;
        for (auto candidate = tool_services_.candidates.begin();
             candidate != tool_services_.candidates.end(); ++candidate) {
            tool_options->installed_tool_plugins.push_back(candidate->id);
            if (candidate->execution_extension)
                tool_options->execution_extensions.push_back(candidate->id);
            if (candidate->community_observer || candidate->execution_extension)
                tool_options->community_versions.emplace(candidate->id, candidate->version);
            if (!candidate->enabled)
                tool_options->disabled_tool_plugins.push_back(candidate->id);
            tool_options->tool_dependencies.emplace(candidate->id, candidate->dependencies);
            // The adapter gets mount permission only. Keep the actual setting
            // separate so a suspended dependent can be restored automatically.
            candidate->enabled =
                candidate->enabled &&
                read_range::all(candidate->dependencies.begin(), candidate->dependencies.end(),
                                [available = &available](std::string const* id) {
                                    return available->contains(*id);
                                });
            if (candidate->enabled)
                available.insert(candidate->id);
        }
        return {task_owner_.empty() ? std::string{}
                                    : "pal.plugins_builtin." + task_owner_ + ".native_tools",
                std::exchange(tool_services_, {})};
    }
    std::string task_owner() const {
        return task_owner_;
    }
    void task_published(bool attached) noexcept {
        task_attached_ = attached;
    }
    std::unique_ptr<ReviewSourceOperation> review_source(LanguagePortFactory* ports,
                                                         std::string root) const noexcept {
        return task_attached_ && !task_owner_.empty()
                   ? ports->create_bunshin_review_source(transfer::move(root))
                   : nullptr;
    }
};
}
