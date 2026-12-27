#pragma once
#include <tuple>
#include "../include/pal_native/read_range.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include <algorithm>
#include <cstdint>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

namespace pal::native_v1::prompt {
enum class Code { ok, unknown_section, invalid_target, invalid_manifest };
enum class Region { system = 1, developer, user, reminder };
struct Fragment {
    std::string section, target, title, block_id;
    std::int64_t priority, reminder_priority;
    bool body, protocol, overlay;
};
struct Manifest {
    std::vector<Fragment> fragments;
};
inline int rank(Region region, std::string_view id) noexcept;
struct Block {
    std::size_t ordinal;
    Region region;
    std::string id, title;
    std::int64_t priority;
    auto order_key() const noexcept {
        bool prioritized = region == Region::developer || region == Region::reminder;
        return std::tuple{region, rank(region, id), prioritized ? priority : 0,
                          prioritized ? std::string_view(title) : std::string_view{}};
    }
};
struct Plan {
    Code code = Code::ok;
    std::size_t ordinal = 0;
    std::vector<Block> blocks;
};
struct Section {
    std::string_view name, title;
    Region region;
};
inline constexpr Section sections[] = {
    {"identity", "Identity", Region::system},
    {"system_map", "System Map", Region::system},
    {"source_of_truth", "Source of Truth", Region::system},
    {"prompt_context_policy", "Prompt Context Policy", Region::system},
    {"operating_rules", "Operating Rules", Region::system},
    {"priority", "Priority", Region::system},
    {"tool_policy", "Tool Policy", Region::system},
    {"mutation_policy", "Mutation Policy", Region::system},
    {"core_policies", "Core Policies", Region::system},
    {"repository_guidance", "Repository Guidance", Region::developer},
    {"tool_guidance", "Tool Guidance", Region::developer},
    {"personal_context", "Personal Context", Region::developer},
    {"memory_system", "Memory Context", Region::system},
    {"persona", "Persona Defaults", Region::developer},
    {"operating_guidance", "Operating Guidance", Region::developer},
    {"task_flow", "Task Flow", Region::developer},
    {"tool_routing", "Tool Routing", Region::developer},
    {"tool_efficiency", "Tool Efficiency", Region::developer},
    {"memory_guide", "Memory Guide", Region::developer},
    {"skill_guide", "Skill Guide", Region::developer},
    {"knowledge_storage_boundary", "Knowledge Storage Boundary", Region::developer},
    {"requirements_brief", "Requirements Brief", Region::developer},
    {"requirements_policy", "Requirements Policy", Region::developer},
    {"role_contract", "role_contract", Region::developer},
    {"task_acceptance", "Task Acceptance", Region::developer},
    {"task_acceptance_policy", "Task Acceptance Policy", Region::developer},
    {"output_contract", "Output Contract", Region::developer},
    {"memory", "Memory Projection", Region::user},
    {"artifact", "Available Artifacts", Region::user},
    {"runtime", "", Region::reminder}};
inline std::string_view canonical(std::string_view section) noexcept {
    if (section == "system_surfaces")
        return "system_map";
    if (section == "rules")
        return "operating_rules";
    if (section == "memory_routing")
        return "memory_guide";
    if (section == "skill_learning")
        return "skill_guide";
    if (section == "control" || section == "observation" || section == "finalization")
        return "runtime";
    return section;
}
inline std::string_view strip(std::string_view value) noexcept {
    auto start = value.find_first_not_of(" \t\r\n\v\f");
    if (start == value.npos)
        return {};
    return value.substr(start, value.find_last_not_of(" \t\r\n\v\f") - start + 1);
}
inline int rank(Region region, std::string_view id) noexcept {
    if (region == Region::system) {
        constexpr std::string_view order[] = {
            "identity",        "system_map",    "source_of_truth", "prompt_context_policy",
            "operating_rules", "priority",      "core_policies",   "tool_policy",
            "mutation_policy", "memory_context"};
        for (std::size_t i = 0; i < std::size(order); ++i)
            if (id == order[i])
                return int(i);
    }
    if (region == Region::developer) {
        constexpr std::string_view order[] = {"persona",
                                              "system_map",
                                              "operating_guidance",
                                              "repository_guidance",
                                              "tool_guidance",
                                              "task_flow",
                                              "tool_routing",
                                              "tool_efficiency",
                                              "memory_guide",
                                              "skill_guide",
                                              "knowledge_storage_boundary",
                                              "requirements_brief",
                                              "requirements_policy",
                                              "task_acceptance",
                                              "task_acceptance_policy",
                                              "output_contract"};
        for (std::size_t i = 0; i < std::size(order); ++i)
            if (id == order[i])
                return int(i);
    }
    if (region == Region::user) {
        if (id == "memory_current_summary")
            return 0;
        if (id.starts_with("l1_recent_context"))
            return 1;
        if (id == "memory_working_memory")
            return 2;
        return 3;
    }
    if (region == Region::reminder) {
        if (id == "task_flow")
            return 0;
        if (id == "operating_guidance")
            return 1;
        if (id == "memory_guide" || id == "memory_guidance")
            return 2;
        if (id == "skill_guide" || id == "skill_guidance")
            return 3;
        if (id == "tool_efficiency")
            return 4;
    }
    if (region == Region::developer && id == "personal_context")
        return 1001;
    return 1000;
}
class Layout {
  public:
    explicit Layout(unsigned) noexcept {}
    [[nodiscard]] Plan compile(Manifest manifest) const {
        Plan plan;
        plan.blocks.reserve(manifest.fragments.size());
        // Source ordinals are registration order and remain unchanged in all
        // receipts. The legacy stable priority order precedes region placement;
        // overlays follow authored contributions regardless of their priority.
        std::vector<std::size_t> order(manifest.fragments.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::sort(order.begin(), order.end(),
                  [fragments = &manifest.fragments](std::size_t a, std::size_t b) {
                      auto const* left = &(*fragments)[a];
                      auto const* right = &(*fragments)[b];
                      if (left->overlay != right->overlay)
                          return !left->overlay;
                      if (!left->overlay && left->priority != right->priority)
                          return left->priority < right->priority;
                      return a < b;
                  });
        for (auto i : order) {
            auto* f = &manifest.fragments[i];
            if (f->overlay) {
                plan.blocks.push_back({i, Region::reminder, std::exchange(f->block_id, {}),
                                       std::exchange(f->title, {}), f->reminder_priority});
                continue;
            }
            auto section = canonical(f->section);
            auto rule =
                read_range::first(std::begin(sections), std::end(sections),
                                  [section](Section const* r) { return r->name == section; });
            if (rule == std::end(sections))
                return {Code::unknown_section, i, {}};
            if (!f->body && !f->protocol)
                continue;
            Region target;
            if (f->target == "system")
                target = Region::system;
            else if (f->target == "developer")
                target = Region::developer;
            else if (f->target == "user_context")
                target = Region::user;
            else if (f->target == "runtime_reminder")
                target = Region::reminder;
            else
                return {Code::invalid_target, i, {}};
            if (target != rule->region && !(section == "task_flow" && target == Region::reminder))
                return {Code::invalid_target, i, {}};
            std::string id;
            std::string title = std::exchange(f->title, {});
            // The portable developer rank used source_priority or 1000.
            // Keep the raw zero in the source ordering and detached metadata.
            auto priority = target == Region::developer && !f->priority ? 1000 : f->priority;
            if (target == Region::reminder) {
                id.assign(std::string(
                    strip(f->block_id.empty() ? section : std::string_view(f->block_id))));
                if (title.empty())
                    title.assign(id);
                priority = f->reminder_priority;
            } else if (target == Region::user) {
                id.assign(f->block_id.empty()
                              ? (section == "memory" ? "memory_projection" : "available_artifacts")
                              : std::exchange(f->block_id, {}));
            } else {
                id.assign(section == "memory_system" ? "memory_context" : std::string(section));
            }
            if (title.empty() && target != Region::reminder)
                title.assign(rule->title);
            plan.blocks.push_back({i, target, transfer::move(id), transfer::move(title), priority});
        }
        std::ranges::stable_sort(plan.blocks, {}, &Block::order_key);
        return plan;
    }
};
}
