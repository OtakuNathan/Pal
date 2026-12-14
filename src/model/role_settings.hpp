#pragma once
#include "role_model_read.hpp"
#include "request_policy.hpp"
#include "pal_native/utf8_validate.hpp"
#include <limits>
#include <map>
#define SM_DEF "role_settings_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::role_settings {
inline constexpr unsigned contract_version = 1;
using Code = settings::Code;
struct Status {
    Code code = Code::ok;
    int sqlite_code{};
    bool ok() const noexcept {
        return code == Code::ok;
    }
};
enum class Operation : unsigned { initialize, get, set, erase, refresh, begin, commit, rollback };
struct Command {
    Operation operation;
    std::uint64_t ticket{};
    std::string key;
    std::optional<std::string> value;
    std::vector<settings::Expectation> seed;
};
struct Reply {
    Status status{};
    std::optional<std::string> value;
    std::uint64_t ticket{};
    bool existed{};
};
inline constexpr unsigned effort_contract_version = 1;
struct EffortEntry {
    std::string endpoint;
    std::vector<std::string> declared;
    std::optional<std::vector<std::string>> allowed;
    std::string default_level;
};
struct EffortBatch {
    bool valid = true;
    std::uint64_t ticket{};
    bool persist = false;
    std::vector<EffortEntry> entries;
};
struct EffortBatchReply {
    Status status{};
    std::vector<policy::EffortSettingDecision> decisions;
};
using Phase = jacquard::RoleSettingsPhase;
inline constexpr bool step(Phase::State from, Phase::Event event, Phase::State to) noexcept {
    for (auto edge : Phase::Tab::kEdges)
        if (edge.from == from && edge.event == event && edge.to == to)
            return true;
    return false;
}
class Owner final {
    using Values = std::map<std::string, std::optional<std::string>, std::less<>>;
    struct Frame {
        std::uint64_t ticket;
        Values values;
    };
    std::optional<role_read::Owner> reader_;
    Values live_;
    std::vector<std::string> keys_;
    std::vector<Frame> frames_;
    std::uint64_t next_ = 1;
    bool initialized_ = false;
    static Status translate(settings::Reply value) noexcept {
        return {value.code, value.sqlite_code};
    }
    static bool text(std::string_view value, bool required = true) noexcept {
        return (!required || !value.empty()) && value.find('\0') == value.npos &&
               utf8::valid_utf8(value);
    }
    bool exact(std::uint64_t ticket) const noexcept {
        return frames_.empty() ? ticket == 0 : ticket == frames_.back().ticket;
    }
    Values& current() noexcept {
        return frames_.empty() ? live_ : frames_.back().values;
    }
    Reply lookup(std::string key) {
        auto& values = current();
        auto found = values.find(key);
        if (found != values.end())
            return {{}, found->second};
        auto observed = reader_->setting(key);
        if (!observed)
            return {translate(std::move(observed))};
        auto [placed, _] = values.emplace(std::move(key), std::move(observed.value));
        return {{}, placed->second};
    }
    Reply initialize(std::vector<settings::Expectation> seed) {
        if (initialized_ || seed.empty())
            return {{Code::invalid}};
        Values candidate;
        std::vector<std::string> keys;
        keys.reserve(seed.size());
        for (auto& row : seed) {
            if (!text(row.key) ||
                (row.key != "active_llm_endpoint_id" &&
                 (!row.key.starts_with("think_level:") || row.key.size() == 12)) ||
                (row.value && !utf8::valid_utf8(*row.value)))
                return {{Code::invalid}};
            keys.push_back(row.key);
            if (!candidate.emplace(std::move(row.key), std::move(row.value)).second)
                return {{Code::invalid}};
        }
        if (!candidate.contains("active_llm_endpoint_id"))
            return {{Code::invalid}};
        keys_ = std::move(keys);
        live_ = std::move(candidate);
        initialized_ = true;
        return {};
    }

  public:
    Status configure(std::string path) {
        reader_.emplace(role_read::contract_version, std::move(path));
        return translate(reader_->status());
    }
    // One data operation on the same existing owner lane and ticket.
    // Ordered default repairs survive a later declaration refusal, matching
    // the old snapshot loop. A failed row never publishes its own repair.
    EffortBatchReply resolve_efforts(EffortBatch batch) {
        if (!batch.valid)
            return {{Code::invalid}};
        if (!reader_ || !reader_->status() || !initialized_)
            return {{Code::unavailable}};
        if (!exact(batch.ticket))
            return {{batch.ticket ? Code::stale : Code::busy}};
        EffortBatchReply result;
        result.decisions.reserve(batch.entries.size());
        for (auto& entry : batch.entries) {
            if (!text(entry.endpoint) ||
                ::pal::native_v1::text::strip(entry.endpoint) != entry.endpoint) {
                result.status = {Code::invalid};
                break;
            }
            auto key = "think_level:" + entry.endpoint;
            auto& values = current();
            auto found = values.find(key);
            std::optional<std::string> observed;
            if (found != values.end())
                observed = found->second;
            else {
                auto read = reader_->setting(key);
                if (!read) {
                    result.status = translate(std::move(read));
                    break;
                }
                observed = std::move(read.value);
            }
            if (observed && !utf8::valid_utf8(*observed)) {
                result.status = {Code::invalid};
                break;
            }
            auto normalized = observed ? ::pal::native_v1::text::strip(*observed) : std::string{};
            for (auto& ch : normalized)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            auto decision = policy::resolve_effort_setting(
                {std::move(entry.declared), std::move(entry.allowed), std::move(normalized),
                 std::move(entry.default_level)});
            const auto accepted = decision.code == policy::EffortSettingCode::ok;
            if (accepted) {
                if (batch.persist && decision.needs_persistence && decision.effective)
                    values.insert_or_assign(std::move(key), *decision.effective);
                else if (found == values.end())
                    values.emplace(std::move(key), std::move(observed));
            }
            result.decisions.push_back(std::move(decision));
            if (!accepted)
                break;
        }
        return result;
    }
    Reply apply(Command value) {
        using S = Phase::State;
        using E = Phase::Event;
        if (!reader_ || !reader_->status())
            return {{Code::unavailable}};
        if (value.operation == Operation::initialize) {
            if (value.ticket || !value.key.empty() || value.value)
                return {{Code::invalid}};
            return initialize(std::move(value.seed));
        }
        if (!initialized_)
            return {{Code::unavailable}};
        if (!value.seed.empty())
            return {{Code::invalid}};
        if (!exact(value.ticket))
            return {{value.ticket ? Code::stale : Code::busy}};
        if (value.operation == Operation::begin || value.operation == Operation::commit ||
            value.operation == Operation::rollback || value.operation == Operation::refresh) {
            if (!value.key.empty() || value.value)
                return {{Code::invalid}};
        } else if (!text(value.key) || (value.operation != Operation::set && value.value) ||
                   (value.operation == Operation::set &&
                    (!value.value || !utf8::valid_utf8(*value.value))))
            return {{Code::invalid}};
        switch (value.operation) {
        case Operation::get:
            return lookup(std::move(value.key));
        case Operation::set:
            current().insert_or_assign(std::move(value.key), value.value);
            return {{}, std::move(value.value)};
        case Operation::erase: {
            auto before = lookup(value.key);
            if (!before.status.ok())
                return before;
            current().insert_or_assign(std::move(value.key), std::nullopt);
            return {{}, {}, 0, before.value.has_value()};
        }
        case Operation::refresh: {
            auto observed = reader_->snapshot(keys_);
            if (!observed.storage)
                return {translate(std::move(observed.storage))};
            Values candidate;
            for (auto& row : observed.current)
                candidate.emplace(std::move(row.key), std::move(row.value));
            if (candidate.size() != keys_.size())
                return {{Code::invalid}};
            current() = std::move(candidate);
            return {};
        }
        case Operation::begin: {
            if (!step(S::Start, E::Begin, S::Open) || frames_.size() >= 64 ||
                next_ == std::numeric_limits<std::uint64_t>::max())
                return {{Code::busy}};
            auto ticket = next_++;
            auto candidate = current();
            frames_.push_back({ticket, std::move(candidate)});
            return {{}, {}, ticket};
        }
        case Operation::commit:
        case Operation::rollback: {
            const bool commit = value.operation == Operation::commit;
            if (!value.ticket || !step(S::Open, commit ? E::Commit : E::Rollback,
                                       commit ? S::Committed : S::RolledBack))
                return {{Code::invalid}};
            if (commit) {
                auto candidate = std::move(frames_.back().values);
                frames_.pop_back();
                current() = std::move(candidate);
            } else
                frames_.pop_back();
            return {};
        }
        case Operation::initialize:
            break;
        }
        return {{Code::invalid}};
    }
};
}
