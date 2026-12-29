#pragma once
#include "package_artifact.hpp"
#include "package_switch.hpp"
#include "../persistence/io.hpp"

namespace pal::native_v1::config::packages::publication {
// Caller keeps the install fence. Pin both directory identities so a late
// rollback cannot exchange a different generation with the archive.
struct Files {
    persistence::Descriptor archive, destination, candidate, prior;
    std::string name, id, job;
    [[nodiscard]] Receipt exchange(Ticket) const;
    [[nodiscard]] std::optional<Failure> discard_candidate() const;
};
struct Input {
    std::string job, root;
    Record identity;
    artifact::Files host;
    ir::Json record;
};
using Staged = std::variant<Files, Failure>;
[[nodiscard]] Staged stage_files(Input, std::stop_token);
[[nodiscard]] inline Staged stage_files(Input input) {
    return stage_files(transfer::move(input), {});
}

}
