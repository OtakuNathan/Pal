#include <pal_native/json_write.hpp>
// Test-only selected assembly. It declares opaque compact for the private
// loopback fixture, preserving the normal cold access and shape contracts.
// No production route policy, URL or credential is changed.
#include "builtin_binding_policy.hpp"
#include "builtin_cache_lifetime.hpp"
#include "pal_native/model_assembly.hpp"
#include "api_key_access.hpp"

namespace pal::native_v1::model {
namespace {
struct Fixture final {
    static BindingPolicy describe_binding(BindingPolicyQuery query) noexcept {
        if ((query.shape != "openai_response" && query.shape != "anthropic_messages") ||
            !query.url.starts_with("http://127.0.0.1:") || !query.strict_endpoint || !query.cold ||
            query.auth != "api_key_ref" || query.transport != "http")
            return {};
        auto shape = query.shape;
        auto origin = query.cold->replay_origin;
        auto levels = query.cold->levels;
        auto result = assembly::binding::compile(transfer::move(query));
        if (!result.valid || !result.cold)
            return result;
        result.route.compact.assign(shape == "openai_response" ? "openai_responses" : shape);
        result.route.counter.assign(shape);
        result.route.compact_with_tools = true;
        wire_json::put(&result.cold->mount_options, "compact", true);
        wire_json::put(&result.cold->mount_options, "count_input", true);
        wire_json::put(&result.cold->mount_options, "native_origin", transfer::move(origin));
        wire_json::put(&result.cold->mount_options, "thinking_levels", transfer::move(levels));
        return result;
    }
    static CacheLifetime describe_cache(CacheLifetimeQuery query) noexcept {
        return assembly::builtin_cache_lifetime(transfer::move(query));
    }
    static ServiceBinding bind(EndpointConfig config, IoPorts ports, ShapeFactory shape,
                               StrategyAccess strategy) noexcept {
        if (!shape || config.model_id.empty() || !config.base_url.starts_with("http://127.0.0.1:"))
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
                                                "fixture_opaque_assembly",
                                                Fixture::bind,
                                                Fixture::describe_cache,
                                                Fixture::describe_binding,
                                                key_or_local_selection};
    return &descriptor;
}
