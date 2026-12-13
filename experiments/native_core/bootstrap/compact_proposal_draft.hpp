#pragma once
#include <string>

namespace pal::native_v1::bootstrap {
// Detached owner-side proposal, never part of the L/R semantic summary.
struct CompactProposalDraft {
    std::string batch, candidates, diagnostics;
};
}
