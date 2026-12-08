#include "core_guidance.hpp"
#include "repository_guidance.hpp"
#include "core_instruction_policy.hpp"

namespace pal::native_v1::prompt {
EpochContribution repository_work_contribution(bool cold) {
  return {{"operating_guidance", "developer", "Operating Guidance", "", 90, 0, true, false, false},
          {"core.operating_guidance", "", false, false},
          cold ? std::optional<std::string>(repository_work_guidance) : std::nullopt,
          {},
          ContributionLifetime::fixed_epoch};
}
std::vector<EpochContribution> with_core_fixed_authors(std::vector<EpochContribution> authors) {
  authors.reserve(authors.size() + core_system_instructions.size() + 1);
  for(auto item : core_system_instructions)
    authors.push_back({{std::string(item.section), "system", std::string(item.title), "", item.priority, 0, true, false, false},
                       {"core.prompt.minimal_rules", "", false, false},
                       std::string(item.text), {}, ContributionLifetime::fixed_epoch});
  authors.push_back(repository_work_contribution(true));
  return authors;
}

}
