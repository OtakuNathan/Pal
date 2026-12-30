#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_usage_values.hpp"
#include "pal_native/text_trim.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <type_traits>
#include <utility>

namespace pal::native_v1::model::usage {
namespace detail {
template <class T> bool add(T* target, T value) noexcept {
    if constexpr (std::is_unsigned_v<T>) {
        if (value > std::numeric_limits<T>::max() - *target)
            return false;
    } else {
        if ((value > 0 && *target > std::numeric_limits<T>::max() - value) ||
            (value < 0 && *target < std::numeric_limits<T>::min() - value))
            return false;
    }
    *target += value;
    return true;
}
inline bool known(Facts const* value, std::string_view field) {
    if (std::find(value->fields.begin(), value->fields.end(), field) != value->fields.end())
        return true;
    if (!value->reported || !value->legacy_unknown || !value->fields.empty())
        return false;
    if (field == "input_tokens")
        return value->input != 0;
    if (field == "output_tokens")
        return value->output != 0;
    if (field == "cached_input_tokens")
        return value->cached != 0;
    if (field == "cache_write_input_tokens")
        return value->written != 0;
    if (field == "reasoning_tokens")
        return value->reasoning != 0;
    if (field == "cost")
        return value->cost != 0;
    return false;
}
inline bool partition(Facts const* value) {
    return known(value, "input_tokens") && known(value, "cached_input_tokens") &&
           known(value, "cache_write_input_tokens");
}
inline std::optional<Facts> sum(Facts left, Facts right) {
    // Match the legacy aggregation of separately reported attempts: field
    // presence is the intersection, not an inference from a numeric zero.
    Facts output = left;
    if (!add(&output.input, right.input) || !add(&output.uncached, right.uncached) ||
        !add(&output.cached, right.cached) || !add(&output.written, right.written) ||
        !add(&output.output, right.output) || !add(&output.reasoning, right.reasoning))
        return {};
    output.cost = left.cost + right.cost;
    if (!std::isfinite(output.cost))
        return {};
    output.reasoning_reported = left.reasoning_reported && right.reasoning_reported;
    output.reported = left.reported || right.reported;
    output.legacy_unknown = false;
    output.fields.clear();
    for (auto field : {"input_tokens", "output_tokens", "cached_input_tokens",
                       "cache_write_input_tokens", "reasoning_tokens", "cost"})
        if (known(&left, field) && known(&right, field))
            output.fields.emplace_back(field);
    if (left.anomaly.empty())
        output.anomaly.assign(std::exchange(right.anomaly, {}));
    else if (!right.anomaly.empty() && left.anomaly != right.anomaly)
        output.anomaly.assign(left.anomaly < right.anomaly ? left.anomaly + "," + right.anomaly
                                                           : right.anomaly + "," + left.anomaly);
    return output;
}
inline std::uint64_t nonnegative(std::int64_t value) noexcept {
    return value > 0 ? static_cast<std::uint64_t>(value) : 0;
}
inline double ratio(std::uint64_t a, std::uint64_t b) noexcept {
    return b ? static_cast<double>(a) / static_cast<double>(b) : 0.;
}
struct Bucket {
    Identity identity;
    std::uint64_t successes{}, failures{}, responses{}, failed_attempts{}, reported{},
        reasoning_reported{}, hits{};
    struct Latest {
        Facts facts;
        std::uint64_t responses;
    };
    std::optional<Facts> usage{};
    std::optional<Latest> latest{};
    double cost() const noexcept {
        return usage ? usage->cost : 0.;
    }
    std::uint64_t cost_unknown{}, partition_unknown{}, accounted{};
    bool sums_valid() const noexcept {
        return failures <= std::numeric_limits<std::uint64_t>::max() - successes &&
               failed_attempts <= std::numeric_limits<std::uint64_t>::max() - responses;
    }
    bool add_attempt(Facts value) {
        if (!std::isfinite(value.cost))
            return false;
        auto cost_known = known(&value, "cost"), partition_known = partition(&value);
        if (!usage)
            usage.emplace(transfer::move(value));
        else {
            auto combined = sum(*usage, transfer::move(value));
            if (!combined)
                return false;
            usage.emplace(*transfer::move(combined));
        }
        return add(&accounted, std::uint64_t{1}) &&
               add(&cost_unknown, static_cast<std::uint64_t>(!cost_known)) &&
               add(&partition_unknown, static_cast<std::uint64_t>(!partition_known));
    }
    bool success(Facts value, std::uint64_t count, bool already_accounted) {
        if (!std::isfinite(value.cost) || !add(&successes, std::uint64_t{1}))
            return false;
        if (!already_accounted && (!add(&responses, count) || !add_attempt(value)))
            return false;
        if (!add(&reported, static_cast<std::uint64_t>(value.reported)) ||
            !add(&reasoning_reported,
                 static_cast<std::uint64_t>(value.reported && value.reasoning_reported)) ||
            !add(&hits, static_cast<std::uint64_t>(value.cached > 0)))
            return false;
        latest.emplace(Latest{transfer::move(value), count});
        return sums_valid();
    }
    bool attempt(Facts value, bool success) {
        return add(&(success ? responses : failed_attempts), std::uint64_t{1}) &&
               add_attempt(transfer::move(value)) && sums_valid();
    }
    bool fail_request() noexcept {
        if (!sums_valid() || failures == std::numeric_limits<std::uint64_t>::max() - successes)
            return false;
        ++failures;
        return true;
    }
    Report report() const {
        Report out;
        out.endpoint_id.assign(identity.endpoint);
        out.model_id.assign(identity.model);
        out.provider.assign(identity.provider);
        out.request_count = successes + failures;
        out.successful_request_count = successes;
        out.failed_request_count = failures;
        out.provider_request_count = responses + failed_attempts;
        out.provider_response_count = responses;
        out.failed_attempt_count = failed_attempts;
        out.cost_unknown_attempt_count = cost_unknown;
        out.cost_complete = accounted > 0 && cost_unknown == 0;
        out.cache_partition_unknown_attempt_count = partition_unknown;
        out.usage_reported_request_count = reported;
        out.usage_reporting_rate = ratio(reported, successes);
        out.reasoning_usage_reported_request_count = reasoning_reported;
        out.reasoning_usage_reporting_rate = ratio(reasoning_reported, successes);
        out.cache_hit_request_count = hits;
        if (latest) {
            out.latest_input_tokens = nonnegative(latest->facts.input);
            out.latest_output_tokens = nonnegative(latest->facts.output);
            out.latest_reasoning_tokens = nonnegative(latest->facts.reasoning);
            out.latest_reasoning_tokens_reported = latest->facts.reasoning_reported;
            out.latest_usage_reported = latest->facts.reported;
            out.latest_provider_response_count = latest->responses;
        }
        out.request_cache_hit_rate = ratio(hits, successes);
        if (usage) {
            out.input_tokens = nonnegative(usage->input);
            out.uncached_input_tokens = nonnegative(usage->uncached);
            out.cached_input_tokens = nonnegative(usage->cached);
            out.cache_write_input_tokens = nonnegative(usage->written);
            out.output_tokens = nonnegative(usage->output);
            out.reasoning_tokens = nonnegative(usage->reasoning);
            out.reasoning_tokens_reported = usage->reasoning_reported;
            out.cost = std::max(0., usage->cost);
            out.reported = usage->reported;
            out.reported_fields.assign(usage->fields.begin(), usage->fields.end());
            out.usage_anomaly.assign(usage->anomaly);
            out.cache_partition_reported = partition(&*usage);
        }
        out.token_cache_ratio = ratio(out.cached_input_tokens, out.input_tokens);
        out.cache_hit_rate = out.token_cache_ratio;
        out.cache_write_ratio = ratio(out.cache_write_input_tokens, out.input_tokens);
        return out;
    }
};
}

class Ledger {
    std::optional<Configure> config_;
    // Absence means that this stream has not committed a record yet.
    std::optional<detail::Bucket> total_, keepalive_;
    static double cost(std::optional<detail::Bucket> const* row) noexcept {
        return *row ? (**row).cost() : 0.;
    }
    double estimated_{};
    std::uint64_t revision_{};
    [[nodiscard]] bool available_revision() const noexcept {
        return revision_ < std::numeric_limits<std::uint64_t>::max();
    }
    std::map<std::string, detail::Bucket, std::less<>> endpoints_;
    std::map<std::pair<std::string, std::string>, bool> attempts_;

    template <class F> Reply endpoint_update(Identity identity, F apply) {
        if (!available_revision())
            return {Code::overflow};
        auto key = text::strip(std::exchange(identity.endpoint, {}));
        if (key.empty())
            key.assign("unknown");
        identity.endpoint.assign(key);
        auto prior = endpoints_.find(key);
        detail::Bucket candidate =
            prior == endpoints_.end() ? detail::Bucket{transfer::move(identity)} : prior->second;
        auto total = total_.value_or(detail::Bucket{});
        // Both buckets are prepared before committing either. Normal typed
        // refusals cannot leave the endpoint and total counters divergent.
        if (!apply(&candidate) || !apply(&total) ||
            !std::isfinite(total.cost() + cost(&keepalive_)))
            return {Code::overflow};
        endpoints_.insert_or_assign(transfer::move(key), transfer::move(candidate));
        total_.emplace(transfer::move(total));
        ++revision_;
        return {Code::ok, true};
    }
    Reply attempt(Attempt value) {
        auto identity = std::pair(value.identity.endpoint, value.attempt_id);
        if (attempts_.contains(identity))
            return {Code::ok, false};
        if (!std::isfinite(value.value.cost) || !std::isfinite(value.estimated_cost))
            return {Code::invalid};
        if (value.keepalive) {
            if (!available_revision())
                return {Code::overflow};
            auto candidate = keepalive_.value_or(detail::Bucket{});
            auto estimated = estimated_ + value.estimated_cost;
            if (!std::isfinite(estimated) || !candidate.attempt(value.value, value.success) ||
                (value.success ? !candidate.success(std::exchange(value.value, {}), 1, true)
                               : !candidate.fail_request()) ||
                !std::isfinite(cost(&total_) + candidate.cost()))
                return {Code::overflow};
            keepalive_.emplace(transfer::move(candidate));
            estimated_ = estimated;
            ++revision_;
        } else {
            auto result = endpoint_update(std::exchange(value.identity, {}),
                                          [facts = std::exchange(value.value, {}),
                                           success = value.success](detail::Bucket* bucket) {
                                              return bucket->attempt(facts, success);
                                          });
            if (result.code != Code::ok)
                return result;
        }
        attempts_.emplace(transfer::move(identity), value.success && !value.keepalive);
        return {Code::ok, true};
    }
    Reply snapshot() const {
        Snapshot value{config_->scope,
                       config_->started_at,
                       total_ ? total_->report() : Report{},
                       keepalive_ ? keepalive_->report() : Report{},
                       estimated_,
                       cost(&total_) + cost(&keepalive_),
                       {},
                       revision_};
        value.by_endpoint.reserve(endpoints_.size());
        for (auto entry = endpoints_.cbegin(); entry != endpoints_.cend(); ++entry)
            value.by_endpoint.push_back(entry->second.report());
        return {Code::ok, true, transfer::move(value)};
    }

  public:
    [[nodiscard]] bool configured() const noexcept {
        return config_.has_value();
    }
    // Only the human submission stream owner calls this after its exact physical
    // join. Logical failure and a proven failed provider attempt commit
    // atomically to both endpoint and total counters.
    [[nodiscard]] Reply finish_human(Identity identity, std::optional<Facts> terminal,
                                     bool submitted, bool success) {
        if (!config_)
            return {Code::unavailable};
        if (success && (!terminal || !submitted))
            return {Code::invalid};
        auto result =
            endpoint_update(transfer::move(identity), [terminal = transfer::move(terminal),
                                                       submitted, success](detail::Bucket* bucket) {
                if (success)
                    return bucket->success(*terminal, 1, false);
                if (submitted && !bucket->attempt(terminal.value_or(Facts{}), false))
                    return false;
                return bucket->fail_request();
            });
        return result.code == Code::ok && result.accepted ? snapshot() : result;
    }
    // A logical result may aggregate multiple physically accounted responses.
    // Validate the entire exact receipt set before updating either bucket.
    [[nodiscard]] Reply finish_joined(std::string endpoint, std::string model, Facts value,
                                      std::uint64_t count, std::vector<std::string> ids) {
        if (!config_)
            return {Code::unavailable};
        auto found = endpoints_.find(endpoint);
        if (found == endpoints_.end() || found->second.identity.model != model || count == 0 ||
            count != ids.size())
            return {Code::invalid};
        std::set<std::string_view> unique;
        for (auto id = ids.cbegin(); id != ids.cend(); ++id) {
            auto attempt = attempts_.find({endpoint, *id});
            if (id->empty() || !unique.insert(*id).second || attempt == attempts_.end() ||
                !attempt->second)
                return {Code::invalid};
        }
        auto result = endpoint_update(
            found->second.identity, [facts = transfer::move(value), count](detail::Bucket* bucket) {
                return bucket->success(facts, count, true);
            });
        if (result.code == Code::ok && result.accepted)
            for (auto id = ids.cbegin(); id != ids.cend(); ++id)
                attempts_.find({endpoint, *id})->second = false;
        return result;
    }
    [[nodiscard]] Reply apply(Command command) {
        return std::visit(
            [this](auto value) -> Reply {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, Configure>) {
                    if (config_ || value.scope.empty() || value.started_at.empty())
                        return {Code::invalid};
                    config_.emplace(transfer::move(value));
                    revision_ = 1;
                    return {Code::ok, true};
                } else {
                    if (!config_)
                        return {Code::unavailable};
                    if constexpr (std::is_same_v<T, Success>) {
                        if (!std::isfinite(value.value.cost))
                            return {Code::invalid};
                        auto count = static_cast<std::uint64_t>(
                            std::max<std::int64_t>(1, value.provider_responses));
                        return endpoint_update(
                            std::exchange(value.identity, {}),
                            [facts = std::exchange(value.value, {}), count,
                             accounted = value.accounted](detail::Bucket* bucket) {
                                return bucket->success(facts, count, accounted);
                            });
                    } else if constexpr (std::is_same_v<T, Attempt>)
                        return attempt(transfer::move(value));
                    else if constexpr (std::is_same_v<T, FailedAttempt>)
                        return endpoint_update(
                            std::exchange(value.identity, {}),
                            [](detail::Bucket* bucket) { return bucket->attempt({}, false); });
                    else if constexpr (std::is_same_v<T, FailedRequest>) {
                        if (!available_revision())
                            return {Code::overflow};
                        auto total = total_.value_or(detail::Bucket{});
                        if (!total.fail_request())
                            return {Code::overflow};
                        auto found = endpoints_.find(value.endpoint);
                        if (!value.endpoint.empty() && found != endpoints_.end()) {
                            // The only remaining mutation is a checked scalar increment.
                            if (!found->second.fail_request())
                                return {Code::overflow};
                        }
                        total_.emplace(transfer::move(total));
                        ++revision_;
                        return {Code::ok, true};
                    } else
                        return snapshot();
                }
            },
            transfer::move(command));
    }
};
}
