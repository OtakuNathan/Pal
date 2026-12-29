#pragma once
#include "pal_native/model_cache_lifetime.hpp"
#include <cctype>
#include <string_view>

namespace pal::native_v1::model::assembly {
inline std::string lower(std::string value) {
    for (auto c = value.begin(); c != value.end(); ++c)
        *c = static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
    return value;
}
inline std::string trim(std::string value) {
    auto first = value.find_first_not_of(" \r\n\t");
    if (first == value.npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \r\n\t") - first + 1);
}
inline CacheLifetime builtin_cache_lifetime(CacheLifetimeQuery query) noexcept {
    auto provider = lower(trim(query.provider));
    std::optional<std::uint64_t> fallback;
    if (provider == "openai" || provider == "chatgpt" || provider == "openrouter")
        fallback.emplace(1800);
    else if (provider == "anthropic")
        fallback.emplace(300);
    else if (provider == "deepseek")
        fallback.emplace(3600);
    auto result = reminder_lifetime(query, fallback, {});
    if (query.auth != "api_key_ref" || query.transport != "http" || query.requested_ttls.empty())
        return result;
    while (!query.url.empty() && query.url.back() == '/')
        query.url.pop_back();
    bool responses =
        query.shape == "openai_response" &&
        (query.url == "https://api.openai.com/v1" || query.url == "https://openrouter.ai/api/v1");
    bool messages =
        query.shape == "anthropic_messages" &&
        (query.url == "https://api.anthropic.com" || query.url == "https://openrouter.ai/api");
    for (auto ttl = query.requested_ttls.cbegin(); ttl != query.requested_ttls.cend(); ++ttl) {
        if (!(responses && *ttl == "30m") && !(messages && (*ttl == "5m" || *ttl == "1h"))) {
            result.paid.reset();
            return result;
        }
        auto seconds = *ttl == "5m" ? 300u : *ttl == "1h" ? 3600u : 1800u;
        auto found = std::ranges::find(query.paid_terms, seconds, &keepalive::Terms::ttl);
        if (found == query.paid_terms.end()) {
            result.paid.reset();
            return result;
        }
        if (!result.paid || seconds < result.paid->ttl)
            result.paid.emplace(*found);
    }
    return result;
}
}
