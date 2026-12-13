#include "core_guidance.hpp"
#include "../execution/prompt_guidance.hpp"
#include "repository_guidance.hpp"
#include "core_instruction_policy.hpp"

namespace pal::native_v1::prompt {
std::vector<EpochContribution> with_tool_authors(std::vector<EpochContribution> authors,
                                                 ToolGuidance guidance) {
    namespace g = execution::guidance;
    auto add = [&](std::string section, std::string title, std::string text, std::int64_t priority,
                   bool system = false) {
        authors.push_back({{std::move(section), system ? "system" : "developer", std::move(title),
                            "", priority, 0, true, false, false},
                           {"execution.prompt", "", false, false},
                           std::move(text),
                           {},
                           ContributionLifetime::fixed_epoch});
    };
    if (guidance.discovery) {
        add("system_map", "System Map", std::string(g::map), 80, true);
        std::string policy(g::policy);
        if (!guidance.domains.empty()) {
            policy += "\nAvailable search_tools domains (search filters, not plugin names):";
            for (auto const& domain : guidance.domains)
                policy += " " + domain;
        }
        add("tool_policy", "Tool Policy", std::move(policy), 92, true);
        add("operating_guidance", "Operating Guidance", std::string(g::operating), 90);
        add("tool_routing", "Tool Routing", std::string(g::routing), 92);
        add("tool_efficiency", "Tool Efficiency", std::string(g::efficiency), 93);
        add("knowledge_storage_boundary", "Knowledge Storage Boundary",
            "Store durable facts, user preferences, and repair experience in memory, and reusable procedures in skills. Current runtime state is an observation, not durable truth.",
            97);
    }
    for (auto& guide : guidance.guides)
        add(std::move(guide.section), std::move(guide.title), std::move(guide.text),
            guide.priority);
    return authors;
}
EpochContribution repository_work_contribution(bool cold) {
    return {
        {"operating_guidance", "developer", "Operating Guidance", "", 90, 0, true, false, false},
        {"core.operating_guidance", "", false, false},
        cold ? std::optional<std::string>(repository_work_guidance) : std::nullopt,
        {},
        ContributionLifetime::fixed_epoch};
}
std::vector<EpochContribution> with_core_fixed_authors(std::vector<EpochContribution> authors) {
    authors.reserve(authors.size() + core_system_instructions.size() + 1);
    for (auto item : core_system_instructions)
        authors.push_back({{std::string(item.section), "system", std::string(item.title), "",
                            item.priority, 0, true, false, false},
                           {"core.prompt.minimal_rules", "", false, false},
                           std::string(item.text),
                           {},
                           ContributionLifetime::fixed_epoch});
    authors.push_back(repository_work_contribution(true));
    return authors;
}

}
