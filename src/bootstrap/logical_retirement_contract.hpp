#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../history/result_retirement.hpp"
#include "../persistence/journal.hpp"
#include <openssl/sha.h>
#include <array>

namespace pal::native_v1::bootstrap {
class PassiveCheckpointPlan;
// Only a successfully prepared passive owner can mint this receipt.
// Its content digest binds the exact execution contribution which must
// accompany the resulting History publication.
class LogicalRetirementProof final {
    history::LogicalResultCut cut_;
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest_;
    LogicalRetirementProof(history::LogicalResultCut cut,
                           std::array<unsigned char, SHA256_DIGEST_LENGTH> digest)
        : cut_(transfer::move(cut)), digest_(digest) {}
    friend class PassiveCheckpointPlan;

  public:
    [[nodiscard]] bool matches(history::LogicalResultCut const* cut) const noexcept {
        return cut_ == *cut;
    }
    [[nodiscard]] bool matches_contributions(
        std::vector<persistence::ModuleContribution> const* values) const noexcept {
        bool found = false;
        for (auto row = (*values).cbegin(); row != (*values).cend(); ++row) {
            if (row->module_id != "execution")
                continue;
            if (found || row->schema_version != "2")
                return false;
            std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
            if (!SHA256(row->payload.bytes.data(), row->payload.bytes.size(), digest.data()) ||
                digest != digest_)
                return false;
            found = true;
        }
        return found;
    }
};
}
