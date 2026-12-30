#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>

namespace pal::native_v1::model::reminder {
// Observer-only source, tied to the exact admitted catalogue generation.
// It contains no access secret, cache carrier, or invocation permit.
struct CaptureSource {
    replay::CatalogBinding catalog;
    std::string binding;
    CacheLifetimeQuery lifetime;
    bool paid_carrier_capture = false;
    bool cache_turn_plan = false;
};
struct Capture {
    CaptureSource source;
    std::string epoch;
    std::uint64_t estimate;
    double planned;
};
inline double clock_now() noexcept {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
inline std::optional<std::string> utc_now() {
    auto now = std::time(nullptr);
    std::tm time{};
    char buffer[40]{};
    if (now == std::time_t(-1) || !gmtime_r(&now, &time) ||
        !std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S+00:00", &time))
        return {};
    return std::string(buffer);
}
// Evidence is from the physical shape opening. The existing marker receipt
// denotes 30-minute response points; Anthropic points carry their own TTL.
// Use the exact shape estimate when present, otherwise the already measured
// native preflight estimate. Never scan or re-encode the frozen prefix.
inline Capture prepared(Capture value, GenerationEvidence const* evidence) {
    auto* ttls = &value.source.lifetime.requested_ttls;
    ttls->clear();
    if (evidence->anthropic) {
        auto const* recorded = &*evidence->anthropic;
        value.estimate = recorded->estimated_context_tokens;
        for (auto point = recorded->plan.points.begin(); point != recorded->plan.points.end();
             ++point)
            ttls->emplace_back(point->ttl == anthropic_cache::Ttl::hour ? "1h" : "5m");
    } else if (evidence->markers) {
        value.estimate = evidence->markers->estimated_context_tokens;
        ttls->assign(evidence->markers->points.size(), "30m");
    }
    return value;
}
inline bool input_reported(usage::Facts const* value) noexcept {
    return std::find(value->fields.begin(), value->fields.end(), "input_tokens") !=
               value->fields.end() ||
           (value->reported && value->legacy_unknown && value->fields.empty() && value->input != 0);
}
inline keepalive::Usage settlement_usage(ir::Usage const* value) noexcept {
    auto has = [value](std::string_view field) {
        return std::find(value->reported_fields.begin(), value->reported_fields.end(), field) !=
               value->reported_fields.end();
    };
    auto nonnegative = [](std::int64_t n) {
        return static_cast<std::uint64_t>(std::max<std::int64_t>(0, n));
    };
    auto input = nonnegative(value->input_tokens),
         uncached = nonnegative(value->uncached_input_tokens),
         cached = nonnegative(value->cached_input_tokens),
         written = nonnegative(value->cache_write_input_tokens),
         output = nonnegative(value->output_tokens);
    bool valid = value->input_tokens >= 0 && value->uncached_input_tokens >= 0 &&
                 value->cached_input_tokens >= 0 && value->cache_write_input_tokens >= 0 &&
                 value->output_tokens >= 0 && cached <= input && written <= input - cached &&
                 uncached == input - cached - written;
    bool cost_known = has("cost") && std::isfinite(value->cost) && value->cost >= 0.;
    return {input,
            uncached,
            cached,
            written,
            output,
            value->final,
            valid && has("input_tokens") && has("cached_input_tokens") &&
                has("cache_write_input_tokens"),
            has("output_tokens"),
            !valid || !value->usage_anomaly.empty() || (has("cost") && !cost_known),
            cost_known,
            cost_known ? value->cost : 0.};
}
inline std::optional<keepalive::Usage> paid_usage(ir::Usage const* value) noexcept {
    auto usage = settlement_usage(value);
    if (!usage.final || !usage.partition || !usage.output_reported || usage.anomaly ||
        !(usage.cached || usage.written))
        return {};
    return usage;
}
inline std::string lifetime_source(CacheLifetimeSource source) {
    constexpr std::array<std::string_view, 5> names{"fallback_policy", "provider_policy",
                                                    "model_policy", "endpoint_policy",
                                                    "request_cache_ttl"};
    auto index = static_cast<unsigned>(source);
    return index < names.size() ? std::string(names[index]) : std::string{};
}
inline Command successful(Capture capture, CacheLifetime lifetime, double returned,
                          std::string timestamp, bool reported, std::uint64_t input) {
    auto* source = &capture.source;
    return {Action::success,
            {"pal:resident", std::exchange(source->binding, {}), std::exchange(capture.epoch, {}),
             std::exchange(source->catalog.endpoint, {}), std::exchange(source->lifetime.model, {}),
             std::exchange(source->lifetime.provider, {}), lifetime_source(lifetime.source),
             lifetime.ttl, capture.estimate, capture.planned},
            returned,
            transfer::move(timestamp),
            reported,
            input,
            256};
}
}
