#include <pal_native/json_write.hpp>
// Private loopback-only fixture for the actual resident timer and paid
// transaction. Production assembly capability and prices are untouched.
#include "builtin_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "api_key_access.hpp"

namespace pal::native_v1::model {
namespace {
struct Fixture final {
    static BindingPolicy describe_binding(BindingPolicyQuery query) noexcept {
        if (query.shape != "openai_response" || !query.url.starts_with("http://127.0.0.1:") ||
            !query.strict_endpoint || !query.cold || query.auth != "api_key_ref" ||
            query.transport != "http" || query.model != "offline")
            return {};
        auto result = assembly::binding::compile(transfer::move(query));
        if (!result.valid || !result.cold || result.mode != "explicit")
            return {};
        wire_json::put(&result.cold->mount_options, "response_keepalive", true);
        result.cold->paid_carrier_capture = true;
        result.cold->cache_turn_plan = true;
        return result;
    }
    static CacheLifetime describe_cache(CacheLifetimeQuery query) noexcept {
        if (!query.url.starts_with("http://127.0.0.1:") || query.model != "offline" ||
            (query.reminder_ttl != 10 && query.reminder_ttl != 11))
            return {};
        const bool hot = query.reminder_ttl == 11;
        if (query.requested_ttls.empty() ||
            !std::all_of(query.requested_ttls.begin(), query.requested_ttls.end(),
                         [](auto ttl) { return ttl == "30m"; }))
            return {10, CacheLifetimeSource::endpoint, {}};
        return {10, CacheLifetimeSource::model,
                keepalive::Terms{.125, hot ? .5 : 2., 3., 1.5, 10, 4}};
    }
    static ServiceBinding bind(EndpointConfig config, IoPorts ports, ShapeFactory shape,
                               StrategyAccess strategy) noexcept {
        if (!shape || config.model_id != "offline" ||
            !config.base_url.starts_with("http://127.0.0.1:"))
            return {{RegistryCode::invalid_identity}};
        config.strategy.emplace(transfer::move(strategy));
        return api_key::bind(transfer::move(config), transfer::move(ports), transfer::move(shape));
    }
};

}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const*
pal_model_assembly_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr ModelAssemblyV1 descriptor{module_abi,
                                                sizeof(ModelAssemblyV1),
                                                "fixture_paid_assembly",
                                                Fixture::bind,
                                                Fixture::describe_cache,
                                                Fixture::describe_binding,
                                                key_or_local_selection};
    return &descriptor;
}
