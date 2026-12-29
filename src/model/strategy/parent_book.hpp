#pragma once
#include "../../include/pal_native/transfer.hpp"
#include "pal_native/model_continuation.hpp"
#include <algorithm>
#include <deque>

namespace pal::native_v1::model {
template <bool (*Stale)(ParentRejection) noexcept> class ParentBook final {
    std::deque<ParentRecord> records_;

  public:
    bool stale(ParentRejection failure) const noexcept {
        return Stale(transfer::move(failure));
    }
    std::vector<std::string> known(std::string scope) const noexcept {
        std::vector<std::string> ids;
        for (auto record = records_.cbegin(); record != records_.cend(); ++record)
            if (record->scope == scope)
                ids.push_back(record->coordinate.message_id);
        return ids;
    }
    std::optional<ParentChoice> choose(ParentQuery query) const noexcept {
        std::optional<ParentChoice> chosen;
        if (query.scope.empty())
            return chosen;
        for (auto candidate = query.candidates.cbegin(); candidate != query.candidates.cend();
             ++candidate) {
            if (!candidate->items || candidate->items >= query.items ||
                (chosen && chosen->coordinate.items >= candidate->items))
                continue;
            for (auto record = records_.cbegin(); record != records_.cend(); ++record) {
                if (record->scope == query.scope && record->root_digest == query.root_digest &&
                    record->coordinate.message_id == candidate->message_id &&
                    record->coordinate.items == candidate->items &&
                    record->coordinate.digest == candidate->digest) {
                    chosen.emplace(ParentChoice{record->provider_id, *candidate});
                    break;
                }
            }
        }
        return chosen;
    }
    bool remember(ParentRecord record) noexcept {
        if (record.scope.empty() || record.root_digest.size() != 64 || record.provider_id.empty() ||
            record.coordinate.message_id.empty() || !record.coordinate.items ||
            record.coordinate.digest.size() != 64)
            return false;
        // Remember keeps a single record per scoped message, in most-recent order.
        for (auto old = records_.begin(); old != records_.end(); ++old) {
            if (old->scope == record.scope &&
                old->coordinate.message_id == record.coordinate.message_id) {
                records_.erase(old);
                break;
            }
        }
        records_.push_back(transfer::move(record));
        if (records_.size() > 256)
            records_.pop_front();
        return true;
    }
    void retire(std::string provider_id) noexcept {
        auto removed = std::ranges::remove(records_, provider_id, &ParentRecord::provider_id);
        records_.erase(removed.begin(), removed.end());
    }
};
}
