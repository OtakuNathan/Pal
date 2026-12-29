#pragma once
#include "../include/pal_native/transfer.hpp"
#include "cache_deadline.hpp"
#include "pal_native/paid_cache_deadline_values.hpp"

namespace pal::native_v1::model::keepalive {
[[nodiscard]] inline DeadlineResult plan_deadline(cache_configuration::View settings,
                                                  reminder::DeadlinePlan estimate, DeadlineKey key,
                                                  Receipt account, double now) {
    using namespace reminder::deadline_detail;
    if (settings.mode != cache_configuration::Mode::keep_alive || estimate.mode != settings.mode ||
        !std::isfinite(now) || now < 0. || !valid_decimal(settings.lead_seconds) ||
        !at_least(settings.lead_seconds, "30") || !valid_decimal(settings.min_prefix_tokens) ||
        !at_least(settings.min_prefix_tokens, "1024") || !std::isfinite(estimate.expires_at))
        return DeadlineRefusal::invalid;
    if (!settings.enabled)
        return DeadlineRefusal::disabled;
    if (!key.account || !key.carrier || key.turn.empty() || !key.anchor.catalogue ||
        key.anchor.scope != "pal:resident" || key.anchor.binding.empty() ||
        key.anchor.epoch.empty() || key.anchor.endpoint.empty() || key.anchor != estimate.key)
        return DeadlineRefusal::stale;
    if (account.code != Code::ok)
        return DeadlineRefusal::unavailable;
    if (!account.accepted || account.id != key.account)
        return DeadlineRefusal::stale;
    if (!account.terms.ttl || !std::isfinite(account.expires) ||
        account.expires > now + static_cast<double>(account.terms.ttl))
        return DeadlineRefusal::invalid;
    if (account.expires <= now || estimate.expires_at <= now)
        return DeadlineRefusal::expired;
    if (!at_least(std::to_string(estimate.context_tokens), settings.min_prefix_tokens) ||
        !at_least(std::to_string(account.target), settings.min_prefix_tokens))
        return DeadlineRefusal::insufficient_context;
    if (account.in_flight || account.claimed || account.release_carrier ||
        (account.decision != Decision::heartbeat && account.decision != Decision::compact))
        return DeadlineRefusal::no_action;
    if (account.decision == Decision::compact && !account.renewals)
        return DeadlineRefusal::invalid;
    // The paid lifetime starts when the provider request starts, not when
    // the result or timer receipt arrives. Match the legacy fifth-TTL cap.
    const auto lead =
        capped_lead(settings.lead_seconds, static_cast<double>(account.terms.ttl / 5));
    if (lead <= 0.)
        return DeadlineRefusal::no_action;
    return DeadlinePlan{
        transfer::move(key), account.decision, std::max(now, account.expires - lead),
        account.expires,     account.target,   account.attempts,
        account.renewals};
}
}
