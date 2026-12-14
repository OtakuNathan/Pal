#pragma once
#include "pal_native/model_cache_lifetime.hpp"
#include <cctype>
#include <string_view>

namespace pal::native_v1::model::assembly {
inline std::string lower(std::string value) {
    for (auto& c : value)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}
inline std::string trim(std::string value) {
    auto first = value.find_first_not_of(" \r\n\t");
    if (first == value.npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \r\n\t") - first + 1);
}
inline std::string claude(std::string value) {
    value = lower(std::move(value));
    if (value.starts_with("anthropic/"))
        value.erase(0, 10);
    std::replace(value.begin(), value.end(), '.', '-');
    if (value.size() > 9 && value[value.size() - 9] == '-' &&
        std::all_of(value.end() - 8, value.end(), [](char c) { return c >= '0' && c <= '9'; }))
        value.resize(value.size() - 9);
    return value;
}
inline CacheLifetime builtin_cache_lifetime(CacheLifetimeQuery query) noexcept {
    auto provider = lower(trim(query.provider));
    std::optional<std::uint64_t> fallback;
    if (provider == "openai" || provider == "chatgpt" || provider == "openrouter")
        fallback = 1800;
    else if (provider == "anthropic")
        fallback = 300;
    else if (provider == "deepseek")
        fallback = 3600;
    auto result = reminder_lifetime(query, fallback);
    if (query.auth != "api_key_ref" || query.transport != "http" || query.requested_ttls.empty())
        return result;
    while (!query.url.empty() && query.url.back() == '/')
        query.url.pop_back();
    auto model = query.model;
    if (query.shape == "openai_response" &&
        (query.url == "https://api.openai.com/v1" ||
         (query.url == "https://openrouter.ai/api/v1" && model.starts_with("openai/"))) &&
        std::all_of(query.requested_ttls.begin(), query.requested_ttls.end(),
                    [](auto const& ttl) { return ttl == "30m"; })) {
        if (model.starts_with("openai/"))
            model.erase(0, 7);
        std::optional<double> price;
        double read = .05;
        if (model == "gpt-6.2-sol" || model == "gpt-6.1-sol")
            price = 2.;
        else if (model == "gpt-6.2-astra")
            price = 8.;
        else if (model == "gpt-6.1-terra")
            price = .5;
        else if (model == "gpt-6-luna") {
            price = .05;
            read = .1;
        } else if (model == "gpt-6-astra") {
            price = 10.;
            read = .1;
        }
        if (price)
            result.paid = keepalive::Terms{read, 1.25, 5., *price, 1800, 16};
    }
    if (query.shape == "anthropic_messages" && claude(query.model) == "claude-opus-5-5" &&
        (query.url == "https://api.anthropic.com" ||
         (query.url == "https://openrouter.ai/api" && query.model.starts_with("anthropic/"))) &&
        std::all_of(query.requested_ttls.begin(), query.requested_ttls.end(),
                    [](auto const& ttl) { return ttl == "5m" || ttl == "1h"; })) {
        auto short_ttl = std::find(query.requested_ttls.begin(), query.requested_ttls.end(),
                                   "5m") != query.requested_ttls.end();
        result.paid = keepalive::Terms{
            .05, short_ttl ? 1.25 : 2.,    5.,
            4.,  short_ttl ? 300u : 3600u, query.url == "https://openrouter.ai/api" ? 1u : 0u};
    }
    return result;
}
}
