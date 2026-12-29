#include "../../include/pal_native/storage/owner.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "builtin_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "api_key_access.hpp"

namespace pal::native_v1::model {
namespace {
struct DefaultAssembler final {
    static BindingPolicy describe_binding(BindingPolicyQuery query) noexcept {
        return assembly::binding::compile(transfer::move(query));
    }
    static CacheLifetime describe_cache(CacheLifetimeQuery query) noexcept {
        return assembly::builtin_cache_lifetime(transfer::move(query));
    }

    static ServiceBinding bind(EndpointConfig config, IoPorts ports, ShapeFactory shape,
                               StrategyAccess strategy) noexcept {
        if (!shape || config.model_id.empty() || config.base_url.empty())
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
                                                "default_assembly",
                                                DefaultAssembler::bind,
                                                DefaultAssembler::describe_cache,
                                                DefaultAssembler::describe_binding,
                                                key_or_local_selection};
    return &descriptor;
}
