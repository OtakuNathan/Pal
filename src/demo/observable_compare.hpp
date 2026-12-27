#pragma once

#include "pal_native/fixture_contract.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace pal::native_v1::demo {

// Compare a bounded public-behavior projection of already validated evidence.
// It is intentionally separate from v1 trace equality. A match covers ONLY the
// named observations, not routing, archive metadata, timing or all live features.
struct ObservableComparison {
    bool matched{true};
    std::vector<std::string> differences;
    bool truncated = false;
};

ObservableComparison compare_observables(EvidenceReader& native, EvidenceReader& reference,
                                         FixtureCorpus const& corpus,
                                         std::filesystem::path const& native_root,
                                         std::filesystem::path const& reference_root);

} // namespace pal::native_v1::demo
