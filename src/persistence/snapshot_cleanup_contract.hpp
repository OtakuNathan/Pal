#pragma once
#include "values.hpp"
#include <span>
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::bootstrap {
class PassiveCheckpointPlan;
}
namespace pal::native_v1::persistence::snapshot_retirement {
// The resident mints a cleanup plan from its actual Execution owner,
// with exact original and detached-successor module payloads. Ownership
// is transferred to the storage lane; no file capability escapes it.
class Plan final {
    Bytes source_, successor_;
    std::vector<ir::SnapshotRef> retired_;
    Plan(Bytes source, Bytes successor, std::vector<ir::SnapshotRef> retired)
        : source_(transfer::move(source)), successor_(transfer::move(successor)),
          retired_(transfer::move(retired)) {}
    friend class bootstrap::PassiveCheckpointPlan;

  public:
    Plan(Plan&&) noexcept = default;
    Plan& operator=(Plan&&) = delete;
    Plan(Plan const&) = delete;
    Plan& operator=(Plan const&) = delete;
    [[nodiscard]] std::size_t count() const noexcept {
        return retired_.size();
    }
    [[nodiscard]] bool matches_source(std::span<unsigned char const> source) const noexcept {
        return std::ranges::equal(source_, source);
    }
    [[nodiscard]] bool disjoint(std::span<ir::SnapshotRef const> references) const noexcept {
        for (auto ref = references.begin(); ref != references.end(); ++ref)
            for (auto retired = retired_.cbegin(); retired != retired_.cend(); ++retired)
                if (ref->snapshot_id == retired->snapshot_id)
                    return false;
        return true;
    }

    struct Command {
        Bytes source, successor;
        std::vector<ir::SnapshotRef> retired;
    };
    [[nodiscard]] Command consume() && {
        return {std::exchange(source_, {}), std::exchange(successor_, {}),
                std::exchange(retired_, {})};
    }
};
}
