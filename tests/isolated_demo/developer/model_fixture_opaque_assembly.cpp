// Test-only selected assembly. It declares opaque compact for the private
// loopback fixture, preserving the normal cold access and shape contracts.
// No production route policy, URL or credential is changed.
#include "builtin_binding_policy.hpp"
#include "builtin_cache_lifetime.hpp"
#include "pal_native/model_assembly.hpp"
#include "api_key_access.hpp"

namespace pal::native_v1::model {
namespace {
class Fixture final : public ModelAssembler {
  public:
    BindingPolicy describe_binding(BindingPolicyQuery query) const noexcept override {
        if ((query.shape != "openai_response" && query.shape != "anthropic_messages") ||
            !query.url.starts_with("http://127.0.0.1:") || !query.strict_endpoint || !query.cold ||
            query.auth != "api_key_ref" || query.transport != "http")
            return {};
        auto shape = query.shape;
        auto origin = query.cold->replay_origin;
        auto levels = query.cold->levels;
        auto result = assembly::binding::compile(std::move(query));
        if (!result.valid || !result.cold)
            return result;
        result.route.compact = shape == "openai_response" ? "openai_responses" : shape;
        result.route.counter = shape;
        result.route.compact_with_tools = shape == "anthropic_messages";
        result.cold->mount_options["compact"] = true;
        result.cold->mount_options["count_input"] = true;
        result.cold->mount_options["native_origin"] = std::move(origin);
        result.cold->mount_options["thinking_levels"] = std::move(levels);
        return result;
    }
    CacheLifetime describe_cache(CacheLifetimeQuery query) const noexcept override {
        return assembly::builtin_cache_lifetime(std::move(query));
    }
    ServiceBinding bind(EndpointConfig config, IoPorts ports, std::unique_ptr<ShapeFactory> shape,
                        StrategyAccess strategy) noexcept override {
        if (!shape || config.model_id.empty() || !config.base_url.starts_with("http://127.0.0.1:"))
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
                                                "fixture_opaque_assembly", create, destroy};
    return &descriptor;
}
