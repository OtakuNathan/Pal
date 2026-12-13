// Private loopback-only fixture for the actual resident timer and paid
// transaction. Production assembly capability and prices are untouched.
#include "builtin_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "api_key_access.hpp"

namespace pal::native_v1::model {
namespace {
class Fixture final : public ModelAssembler {
  public:
    BindingPolicy describe_binding(BindingPolicyQuery query) const noexcept override {
        if (query.shape != "openai_response" || !query.url.starts_with("http://127.0.0.1:") ||
            !query.strict_endpoint || !query.cold || query.auth != "api_key_ref" ||
            query.transport != "http" || query.model != "offline")
            return {};
        auto result = assembly::binding::compile(std::move(query));
        if (!result.valid || !result.cold || result.mode != "explicit")
            return {};
        result.cold->mount_options["response_keepalive"] = true;
        result.cold->paid_carrier_capture = true;
        result.cold->cache_turn_plan = true;
        return result;
    }
    CacheLifetime describe_cache(CacheLifetimeQuery query) const noexcept override {
        if (!query.url.starts_with("http://127.0.0.1:") || query.model != "offline" ||
            (query.reminder_ttl != 10 && query.reminder_ttl != 11))
            return {};
        const bool hot = query.reminder_ttl == 11;
        if (query.requested_ttls.empty() ||
            !std::all_of(query.requested_ttls.begin(), query.requested_ttls.end(),
                         [](auto const& ttl) { return ttl == "30m"; }))
            return {10, CacheLifetimeSource::endpoint, {}};
        return {10, CacheLifetimeSource::model,
                keepalive::Terms{.125, hot ? .5 : 2., 3., 1.5, 10, 4}};
    }
    ServiceBinding bind(EndpointConfig config, IoPorts ports, std::unique_ptr<ShapeFactory> shape,
                        StrategyAccess strategy) noexcept override {
        if (!shape || config.model_id != "offline" ||
            !config.base_url.starts_with("http://127.0.0.1:"))
            return {{RegistryCode::invalid_identity}};
        config.strategy.emplace(std::move(strategy));
        return api_key::bind(std::move(config), std::move(ports), std::move(shape));
    }
};
ModelAssembler* create() noexcept {
    return new Fixture;
}
void destroy(ModelAssembler* value) noexcept {
    delete value;
}
}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const*
pal_model_assembly_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr ModelAssemblyV1 descriptor{module_abi, sizeof(ModelAssemblyV1),
                                                "fixture_paid_assembly", create, destroy};
    return &descriptor;
}
