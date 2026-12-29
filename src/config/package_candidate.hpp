#pragma once
#include "package_environment.hpp"

namespace pal::native_v1::config::packages {
// Worker output held under the installation fence until the activation
// owner has consumed the publish request. This is not a ready receipt.
struct Candidate {
    std::string root, target;
    Record identity;
    artifact::Files host;
    ir::Json record;
    std::optional<Environment> environment;
};
using CandidateResult = std::variant<Candidate, Failure>;
[[nodiscard]] CandidateResult prepare_candidate(Distribution, std::string root, artifact::Snapshot,
                                                std::stop_token);
[[nodiscard]] inline CandidateResult prepare_candidate(Distribution distribution, std::string root,
                                                       artifact::Snapshot snapshot) {
    return prepare_candidate(transfer::move(distribution), transfer::move(root),
                             transfer::move(snapshot), {});
}

}
