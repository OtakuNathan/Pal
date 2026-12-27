#pragma once
#include <utility>
#include "pal_native/model_usage_values.hpp"

namespace pal::native_v1::model::usage {
// Resident observations can arrive in a different order from the physical
// ledger commits. Only the ledger's explicit revision orders those facts.
class Observation {
    std::optional<Snapshot> current_;
    bool incomplete_ = false;

  public:
    [[nodiscard]] Code accept(Reply reply) {
        auto valid = reply.code == Code::ok && reply.accepted && reply.snapshot &&
                     reply.snapshot->revision && !reply.snapshot->scope.empty() &&
                     !reply.snapshot->started_at.empty();
        if (valid && current_ &&
            (current_->scope != reply.snapshot->scope ||
             current_->started_at != reply.snapshot->started_at))
            valid = false;
        if (!valid) {
            incomplete_ = true;
            current_.reset();
            return reply.code == Code::ok ? Code::invalid : reply.code;
        }
        // A later valid reply cannot prove that an earlier missing physical
        // accounting receipt was settled. Preserve that explicit uncertainty.
        if (!incomplete_ && (!current_ || reply.snapshot->revision > current_->revision))
            current_.emplace(transfer::move(reply).snapshot.value());
        return Code::ok;
    }
    [[nodiscard]] std::optional<Snapshot> view() const {
        return current_;
    }
};
}
