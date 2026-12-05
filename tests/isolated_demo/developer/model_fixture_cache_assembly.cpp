#include "pal_native/model_assembly.hpp"
namespace pal::native_v1::model {
namespace {
class Fixture final : public ModelAssembler {
  public:
    CacheLifetime describe_cache(CacheLifetimeQuery) const noexcept override {
        return {77, CacheLifetimeSource::model, keepalive::Terms{.125, 2., 3., 1.5, 77, 4}};
    }
    BindingPolicy describe_binding(BindingPolicyQuery) const noexcept override {
        BindingPolicy result;
        result.valid = true;
        result.mode = "disabled";
        result.dialect = "none";
        result.affinity = "none";
        result.wire_options = {{"send_temperature", false}, {"instructions", false}};
        result.route = {"", "semantic_checkpoint", 777000, 700000, 1000};
        return result;
    }
    ServiceBinding bind(EndpointConfig config, IoPorts io, std::unique_ptr<ShapeFactory> shape,
                        StrategyAccess strategy) noexcept override {
        if (!shape)
            return {{RegistryCode::bind_refused}};
        config.strategy.emplace(std::move(strategy));
        return shape->bind(std::move(config), std::move(io));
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
                                                "fixture_cache_assembly", create, destroy};
    return &descriptor;
}
