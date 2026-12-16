#pragma once
#include "journal.hpp"
#include "snapshot_cleanup_contract.hpp"
#include "../execution/snapshot_file_failure.hpp"

namespace pal::native_v1::persistence::snapshot_retirement {
namespace files = execution::snapshots::files;
struct Settlement {
    Reply journal{};
    std::optional<files::Failure> physical_failure{};
    std::size_t confirmed{};
    std::size_t requested{};
    [[nodiscard]] bool matches(std::uint64_t source, std::size_t expected,
                               std::string_view spec) const noexcept {
        return expected && requested == expected && confirmed == expected && !physical_failure &&
               journal.failure.ok() && journal.changed &&
               source != std::numeric_limits<std::uint64_t>::max() &&
               journal.sequence == source + 1 && journal.runtime_spec_hash == spec;
    }
};
}
