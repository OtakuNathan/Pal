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
}
