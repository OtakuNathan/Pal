#pragma once
#include "pal_native/model_continuation.hpp"
#include <algorithm>
#include <deque>

namespace pal::native_v1::model {
class ParentBook : public ContinuationPolicy {
    std::deque<ParentRecord> records_;

  public:
    std::vector<std::string> known(std::string scope) const noexcept override {
        std::vector<std::string> ids;
        for (auto const& record : records_)
            if (record.scope == scope)
                ids.push_back(record.coordinate.message_id);
        return ids;
    }
    std::optional<ParentChoice> choose(ParentQuery query) const noexcept override {
        std::optional<ParentChoice> chosen;
        if (query.scope.empty())
            return chosen;
        for (auto const& candidate : query.candidates) {
            if (!candidate.items || candidate.items >= query.items ||
                (chosen && chosen->coordinate.items >= candidate.items))
                continue;
            auto found = std::find_if(records_.begin(), records_.end(), [&](auto const& record) {
                return record.scope == query.scope && record.root_digest == query.root_digest &&
                       record.coordinate.message_id == candidate.message_id &&
                       record.coordinate.items == candidate.items &&
                       record.coordinate.digest == candidate.digest;
            });
            if (found != records_.end())
                chosen = ParentChoice{found->provider_id, candidate};
        }
        return chosen;
    }
    bool remember(ParentRecord record) noexcept override {
        if (record.scope.empty() || record.root_digest.size() != 64 || record.provider_id.empty() ||
            record.coordinate.message_id.empty() || !record.coordinate.items ||
            record.coordinate.digest.size() != 64)
            return false;
        std::erase_if(records_, [&](auto const& old) {
            return old.scope == record.scope &&
                   old.coordinate.message_id == record.coordinate.message_id;
        });
        records_.push_back(std::move(record));
        if (records_.size() > 256)
            records_.pop_front();
        return true;
    }
    void retire(std::string provider_id) noexcept override {
        std::erase_if(records_,
                      [&](auto const& record) { return record.provider_id == provider_id; });
    }
};
}
