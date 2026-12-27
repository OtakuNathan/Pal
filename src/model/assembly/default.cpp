#include "../../include/pal_native/storage/owner.hpp"
#include "../../include/pal_native/transfer.hpp"
#include "builtin_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "api_key_access.hpp"

namespace pal::native_v1::model {
namespace {
class DefaultAssembler final : public ModelAssembler {
  public:
    BindingPolicy describe_binding(BindingPolicyQuery query) const noexcept override {
        return assembly::binding::compile(transfer::move(query));
    }
    CacheLifetime describe_cache(CacheLifetimeQuery query) const noexcept override {
        return assembly::builtin_cache_lifetime(transfer::move(query));
    }

    ServiceBinding bind(EndpointConfig config, IoPorts ports, std::unique_ptr<ShapeFactory> shape,
                        StrategyAccess strategy) noexcept override {
        if (!shape || config.model_id.empty() || config.base_url.empty())
            return {{RegistryCode::invalid_identity}};
        config.strategy.emplace(transfer::move(strategy));
        return api_key::bind(transfer::move(config), transfer::move(ports), transfer::move(shape));
    }
};
ModelAssembler* create() noexcept {
    return storage::try_owner<DefaultAssembler>().release();
}
void destroy(ModelAssembler* value) noexcept {
    std::unique_ptr<ModelAssembler> retired(value);
}
}
}
extern "C" [[gnu::visibility("default")]] pal::native_v1::model::ModelAssemblyV1 const*
pal_model_assembly_v1() noexcept {
    using namespace pal::native_v1::model;
    static constexpr ModelAssemblyV1 descriptor{module_abi, sizeof(ModelAssemblyV1),
                                                "default_assembly", create, destroy};
    return &descriptor;
}
