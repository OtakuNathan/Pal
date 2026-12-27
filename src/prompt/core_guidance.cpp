#include "pal_native/read_range.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "core_guidance.hpp"
#include "../execution/prompt_guidance.hpp"
#include "repository_guidance.hpp"
#include "core_instruction_policy.hpp"

namespace pal::native_v1::prompt {
std::vector<EpochContribution> with_tool_authors(std::vector<EpochContribution> authors,
                                                 ToolGuidance guidance) {
    namespace g = execution::guidance;
    auto add = [authors = &authors](std::string section, std::string title, std::string text,
                                    std::int64_t priority, bool system = false) {
        authors->push_back({{transfer::move(section), system ? "system" : "developer",
                             transfer::move(title), "", priority, 0, true, false, false},
                            {"execution.prompt", "", false, false},
                            transfer::move(text),
                            {},
                            ContributionLifetime::fixed_epoch});
    };
    if (guidance.discovery)
        add("tool_guidance", "Tool Guidance", std::string(g::routing), 92);
    if (read_range::any(guidance.guides.begin(), guidance.guides.end(),
                        [](auto const* guide) { return guide->section == "skill_guide"; }))
        add("system_map", "System Map", "Skills provide reusable procedures and reference manuals.",
            89, true);
    for (auto guide = guidance.guides.begin(); guide != guidance.guides.end(); ++guide) {
        add(std::exchange(guide->section, {}), std::exchange(guide->title, {}),
            std::exchange(guide->text, {}), guide->priority);
    }
    return authors;
}
EpochContribution repository_work_contribution(bool cold) {
    return {
        {"repository_guidance", "developer", "Repository Guidance", "", 90, 0, true, false, false},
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
    auto operating = [authors = &authors](std::string body, int priority) {
        authors->push_back({{"operating_guidance", "developer", "Operating Guidance", "", priority,
                             0, true, false, false},
                            {"core.operating_guidance", "", false, false},
                            transfer::move(body),
                            {},
                            ContributionLifetime::fixed_epoch});
    };
    operating(R"(Answer directly when possible.
Use tools when action, inspection or verification is needed.

Carry authorized implementation work through completion and relevant
verification. Adapt to user corrections and new evidence.

Before finishing, compare the outcome with the user's actual request.
Report material limitations, unresolved failures and omitted checks.
Avoid repeating work that has already been verified.)",
              80);
    operating("Inspect rendered output when making visual claims.", 100);
    authors.push_back(repository_work_contribution(true));
    return authors;
}

}
