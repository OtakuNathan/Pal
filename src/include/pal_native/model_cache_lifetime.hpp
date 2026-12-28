#pragma once
#include "pal_native/keepalive_account_values.hpp"
#include <optional>
#include <vector>
#include <string_view>
#include <algorithm>

namespace pal::native_v1::model {
struct CacheLifetimeQuery {
    std::string provider, model, shape, url, auth, transport;
    std::vector<std::string> requested_ttls;
    std::optional<std::uint64_t> reminder_ttl;
    bool general = false;
    std::vector<keepalive::Terms> paid_terms{};
};
enum class CacheLifetimeSource : std::uint8_t { fallback, provider, model, endpoint, request };
struct CacheLifetime {
    std::uint64_t ttl = 1800;
    CacheLifetimeSource source = CacheLifetimeSource::fallback;
    std::optional<keepalive::Terms> paid;
};
inline CacheLifetime reminder_lifetime(CacheLifetimeQuery query,
                                       std::optional<std::uint64_t> provider = {},
                                       std::optional<std::uint64_t> model = {}) noexcept {
    std::optional<std::uint64_t> requested;
    for (std::string_view ttl : query.requested_ttls) {
        auto seconds = ttl == "5m" ? 300u : ttl == "30m" ? 1800u : ttl == "1h" ? 3600u : 0u;
        if (seconds && (!requested || seconds < *requested))
            requested.emplace(seconds);
    }
    if (requested && (!query.reminder_ttl || *query.reminder_ttl >= *requested))
        return {*requested, CacheLifetimeSource::request, {}};
    if (query.reminder_ttl)
        return {*query.reminder_ttl, CacheLifetimeSource::endpoint, {}};
    if (query.general)
        return {};
    if (model)
        return {*model, CacheLifetimeSource::model, {}};
    if (provider)
        return {*provider, CacheLifetimeSource::provider, {}};
    return {};
}
}
