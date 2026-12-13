#pragma once
#include "values.hpp"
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
        : source_(std::move(source)), successor_(std::move(successor)),
          retired_(std::move(retired)) {}
    friend class bootstrap::PassiveCheckpointPlan;

  public:
    Plan(Plan&&) noexcept = default;
    Plan& operator=(Plan&&) noexcept = default;
    Plan(Plan const&) = delete;
    Plan& operator=(Plan const&) = delete;
    [[nodiscard]] std::size_t count() const noexcept {
        return retired_.size();
    }
    [[nodiscard]] bool matches_source(Bytes const& source) const noexcept {
        return source_ == source;
    }
    [[nodiscard]] bool disjoint(std::vector<ir::SnapshotRef> const& references) const noexcept {
        for (auto const& ref : references)
            for (auto const& retired : retired_)
                if (ref.snapshot_id == retired.snapshot_id)
                    return false;
        return true;
    }

    struct Command {
        Bytes source, successor;
        std::vector<ir::SnapshotRef> retired;
    };
    [[nodiscard]] Command consume() && {
        return {std::move(source_), std::move(successor_), std::move(retired_)};
    }
};
}
