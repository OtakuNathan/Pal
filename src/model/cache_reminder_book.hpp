#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/cache_reminder_values.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <exception>

namespace pal::native_v1::model::reminder {
// Observer-only facts, not provider cache proof or paid-action authority.
// FF owns this bounded book; epoch and recency indices avoid history scans.
class Book {
    using Key = std::pair<std::string, std::string>;
    struct Record {
        Basis basis;
        std::uint64_t serial, tokens;
        double returned;
        std::string utc;
        bool provider_tokens;
    };
    std::map<Key, Record> records_;
    std::map<std::string, Key, std::less<>> epochs_;
    std::map<std::uint64_t, Key> recency_;
    std::uint64_t sequence_ = 1;
    static Receipt refused(Code code) {
        Receipt result;
        result.code = code;
        return result;
    }
    static bool valid_time(double value) noexcept {
        return std::isfinite(value) && value >= 0;
    }
    void remove(Key key) {
        auto found = records_.find(key);
        if (found == records_.end())
            std::terminate();
        epochs_.erase(found->second.basis.epoch);
        recency_.erase(found->second.serial);
        records_.erase(found);
    }

  public:
    Receipt apply(Command command) {
        auto* basis = &command.basis;
        if (!valid_time(command.now))
            return refused(Code::invalid);
        if (command.action == Action::renew) {
            auto found = epochs_.find(basis->epoch);
            if (found != epochs_.end()) {
                auto record = records_.find(found->second);
                if (record == records_.end())
                    std::terminate();
                record->second.returned = command.now;
            }
            return {};
        }
        if (basis->scope.empty() || basis->binding.empty())
            return refused(Code::invalid);
        Key key{basis->scope, basis->binding};
        auto found = records_.find(key);
        if (command.action == Action::snapshot) {
            if (found == records_.end())
                return {};
            auto const* record = &found->second;
            auto remaining =
                std::max(0., double(record->basis.ttl) - (command.now - record->returned));
            return Receipt{Code::ok,      true,           remaining > 0, record->provider_tokens,
                           record->basis, record->tokens, remaining,     record->utc};
        }
        if (command.action != Action::success || basis->epoch.empty() || basis->endpoint.empty() ||
            basis->model.empty() || !basis->ttl || !valid_time(basis->planned) ||
            basis->planned > command.now || command.utc.empty() || command.maximum > 4096)
            return refused(Code::invalid);
        if (found != records_.end() && (found->second.basis.epoch == basis->epoch ||
                                        found->second.basis.planned > basis->planned))
            return {};
        if (epochs_.contains(basis->epoch))
            return refused(Code::invalid);
        if (!sequence_)
            return refused(Code::capacity);
        if (found != records_.end())
            remove(key);
        auto maximum = std::max<std::uint64_t>(1, command.maximum);
        while (records_.size() >= maximum)
            remove(recency_.begin()->second);
        auto serial = sequence_++;
        auto tokens = command.input_reported ? command.input : basis->estimate;
        epochs_.emplace(basis->epoch, key);
        recency_.emplace(serial, key);
        records_.emplace(transfer::move(key),
                         Record{std::exchange(command.basis, {}), serial, tokens, command.now,
                                std::exchange(command.utc, {}), command.input_reported});
        return {};
    }
};
}
