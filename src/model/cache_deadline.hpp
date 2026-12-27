#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/cache_deadline_values.hpp"
#include "pal_native/cache_reminder_values.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <utility>
#include <string>
#include <variant>

namespace pal::native_v1::model::reminder {
namespace deadline_detail {
// The settings Owner produces canonical positive decimal strings,
// potentially wider than uint64_t. Compare without narrowing.
inline bool valid_decimal(std::string_view value) noexcept {
    return !value.empty() && value.front() != '0' &&
           std::ranges::all_of(value, [](char ch) { return ch >= '0' && ch <= '9'; });
}
inline bool at_least(std::string_view value, std::string_view minimum) noexcept {
    return value.size() > minimum.size() || (value.size() == minimum.size() && value >= minimum);
}
inline double capped_lead(std::string_view value, double remaining) noexcept {
    std::uint64_t parsed{};
    auto number = std::from_chars(value.data(), value.data() + value.size(), parsed);
    // An arbitrarily large lead means immediately, not a wrapped duration.
    if (number.ec == std::errc::result_out_of_range)
        return remaining;
    return std::min(remaining, static_cast<double>(parsed));
}
}
namespace deadline_detail {
[[nodiscard]] inline DeadlineResult candidate(cache_configuration::View settings, Receipt observed,
                                              std::uint64_t catalogue, double sampled_at,
                                              double now) {
    if (!catalogue || !std::isfinite(sampled_at) || !std::isfinite(now) || sampled_at < 0. ||
        now < sampled_at || !valid_decimal(settings.lead_seconds) ||
        !at_least(settings.lead_seconds, "30") || !valid_decimal(settings.min_prefix_tokens) ||
        !at_least(settings.min_prefix_tokens, "1024") || observed.code != Code::ok ||
        (settings.mode != cache_configuration::Mode::reminder &&
         settings.mode != cache_configuration::Mode::keep_alive))
        return DeadlineRefusal::invalid;
    if (!settings.enabled)
        return DeadlineRefusal::disabled;
    if (!observed.present)
        return DeadlineRefusal::absent;
    auto* basis = &observed.basis;
    if (basis->scope.empty() || basis->binding.empty() || basis->epoch.empty() ||
        basis->endpoint.empty() || !basis->ttl || !std::isfinite(observed.remaining) ||
        observed.remaining < 0. || observed.remaining > static_cast<double>(basis->ttl))
        return DeadlineRefusal::invalid;
    const auto expires = sampled_at + observed.remaining;
    if (!std::isfinite(expires) || (observed.remaining > 0. && expires <= sampled_at))
        return DeadlineRefusal::invalid;
    if (!observed.eligible || expires <= now)
        return DeadlineRefusal::expired;
    if (!at_least(std::to_string(observed.context_tokens), settings.min_prefix_tokens))
        return DeadlineRefusal::insufficient_context;
    const auto lead = capped_lead(settings.lead_seconds, observed.remaining);
    return DeadlinePlan{{catalogue, std::exchange(basis->scope, {}),
                         std::exchange(basis->binding, {}), std::exchange(basis->epoch, {}),
                         std::exchange(basis->endpoint, {})},
                        std::max(now, expires - lead),
                        expires,
                        observed.context_tokens,
                        settings.mode};
}
}
// sampled_at must be the exact instant used for the observer query.
// Passing the later tick at which the response was delivered would
// extend the model observation and defeat the immutable expiry fence.
[[nodiscard]] inline DeadlineResult plan_deadline(cache_configuration::View settings,
                                                  Receipt observed, std::uint64_t catalogue,
                                                  double sampled_at, double now) {
    auto candidate = deadline_detail::candidate(transfer::move(settings), transfer::move(observed),
                                                catalogue, sampled_at, now);
    // The legacy estimated schedule admits at least one whole second.
    // Time spent joining the query only shortens, never renews, that life.
    if (auto* plan = std::get_if<DeadlinePlan>(&candidate); plan && plan->expires_at - now < 1.)
        return DeadlineRefusal::expired;
    return candidate;
}
// A timer is merely an opportunity to re-observe the exact live anchor.
// A newer anchor or configuration that no longer admits the notice
// cannot be consumed by an older deadline.
[[nodiscard]] inline bool current_deadline(DeadlinePlan plan, cache_configuration::View settings,
                                           Receipt observed, std::uint64_t catalogue,
                                           double sampled_at, double now) {
    if (now >= plan.expires_at || now < plan.notice_at || plan.mode != settings.mode)
        return false;
    auto fresh = deadline_detail::candidate(transfer::move(settings), transfer::move(observed),
                                            catalogue, sampled_at, now);
    auto* current = std::get_if<DeadlinePlan>(&fresh);
    return current && current->key == plan.key;
}
}
