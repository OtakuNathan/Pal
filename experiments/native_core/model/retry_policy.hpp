#pragma once
#include "pal_native/model_types.hpp"

namespace pal::native_v1::model::retry {
// Stable transport/semantic categories, independent of provider names.
enum class Reason : std::uint8_t {
    request,
    credential,
    connection,
    rate_limit,
    server,
    response_error,
    decode_error,
    timeout,
    unknown,
    local_state,
    endpoint_spec_stale,
    item_conflict,
    provider_started,
    subscription_usage_limit,
    subscription_auth,
    subscription_request,
    bad_request
};
enum class Access : std::uint8_t { none, quota, auth, retryable, request, credential };
struct Input {
    Reason fallback = Reason::unknown;
    std::optional<FailureKind> kind{};
    Extent extent = Extent::not_submitted;
    unsigned http_status = 0; // zero means no HTTP status evidence
    Access access = Access::none;
    bool item_conflict = false, accepted = false, semantic = false;
    std::uint32_t attempt = 0, limit = 1; // zero-based index
    std::uint32_t entropy = 0;            // bounded 0..1'000'000, for reproducible jitter
};
struct Decision {
    Reason reason;
    bool provider_started, retry;
    std::uint32_t delay_ms = 0;
};
inline constexpr bool retryable(Reason reason) noexcept {
    return reason == Reason::connection || reason == Reason::rate_limit ||
           reason == Reason::server || reason == Reason::response_error ||
           reason == Reason::decode_error || reason == Reason::timeout || reason == Reason::unknown;
}
inline constexpr Reason classify(Input input) noexcept {
    switch (input.access) {
    case Access::quota:
        return Reason::subscription_usage_limit;
    case Access::auth:
        return Reason::subscription_auth;
    case Access::retryable:
        return Reason::server;
    case Access::request:
        return Reason::subscription_request;
    case Access::credential:
        return Reason::credential;
    case Access::none:
        break;
    }
    if (input.item_conflict)
        return Reason::item_conflict;
    if (input.http_status >= 300) {
        switch (input.http_status) {
        case 401:
        case 403:
            return Reason::credential;
        case 400:
            return Reason::bad_request;
        case 429:
            return Reason::rate_limit;
        case 500:
        case 502:
        case 503:
        case 504:
        case 529:
            return Reason::server;
        default:
            return Reason::unknown;
        }
    }
    if (input.kind) {
        if (input.extent != Extent::not_submitted)
            return Reason::provider_started;
        if (*input.kind == FailureKind::invalid_request || *input.kind == FailureKind::unsupported)
            return Reason::request;
        if (*input.kind == FailureKind::transport)
            return Reason::connection;
        return Reason::local_state;
    }
    return input.fallback;
}
inline constexpr Decision compile(Input input) noexcept {
    auto reason = classify(input);
    // A response-head rejection is different from an accepted request. Any
    // other unknown/submitted extent fences retries and endpoint fallback.
    bool started = input.accepted || input.semantic || reason == Reason::provider_started ||
                   (input.kind && input.extent != Extent::not_submitted && input.http_status < 300);
    bool retry = !started && input.limit && input.attempt < input.limit - 1 && retryable(reason);
    if (!retry)
        return {reason, started, false, 0};
    auto base = std::uint32_t(500u << std::min(input.attempt, 6u));
    auto jitter = (std::uint64_t(base) * std::min(input.entropy, 1000000u)) / 4000000u;
    return {reason, false, true, base + static_cast<std::uint32_t>(jitter)};
}
static_assert(compile({Reason::connection,
                       {},
                       Extent::not_submitted,
                       0,
                       Access::none,
                       false,
                       false,
                       false,
                       0,
                       3,
                       1000000})
                  .delay_ms == 625);
}
