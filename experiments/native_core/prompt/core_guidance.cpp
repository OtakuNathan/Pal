#include "core_guidance.hpp"
#include "repository_guidance.hpp"

namespace pal::native_v1::prompt {
EpochContribution repository_work_contribution(bool cold) {
  return {{"operating_guidance", "developer", "Operating Guidance", "", 90, 0, true, false, false},
          {"core.operating_guidance", "", false, false},
          cold ? std::optional<std::string>(repository_work_guidance) : std::nullopt,
          {},
          ContributionLifetime::fixed_epoch};
}
}
