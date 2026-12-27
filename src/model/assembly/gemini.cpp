#include "../../include/pal_native/storage/owner.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "builtin_binding_policy.hpp"
#include "pal_native/model_assembly.hpp"
#include "api_key_access.hpp"
#include "../strategy/parent_book.hpp"

namespace pal::native_v1::model {
namespace {
std::string lowercase(std::string value) {
    for (auto c = value.begin(); c != value.end(); ++c)
        if (*c >= 'A' && *c <= 'Z')
            *c = static_cast<char>(*c + ('a' - 'A'));
    return value;
}
class InteractionParents final : public ParentBook {
  public:
    bool stale(ParentRejection failure) const noexcept override {
        if (failure.status != 404 || failure.parent_id.empty())
            return false;
        auto message = lowercase(std::exchange(failure.message, {}));
        if (failure.error_status == "NOT_FOUND" && message == "requested entity was not found.")
            return true;
        return (message.find("not found") != std::string::npos ||
                message.find("expired") != std::string::npos) &&
               (message.find(lowercase(transfer::move(failure).parent_id)) != std::string::npos ||
                message.find("previous interaction") != std::string::npos ||
                message.find("previous_interaction_id") != std::string::npos);
    }
};
class InteractionFactory final : public ContinuationFactory {
  public:
    std::unique_ptr<ContinuationPolicy> create() const noexcept override {
        return std::make_unique<InteractionParents>();
    }
};
class GeminiAssembler final : public ModelAssembler {
  public:
    BindingPolicy describe_binding(BindingPolicyQuery query) const noexcept override {
        return assembly::binding::compile(transfer::move(query), false, true);
    }
    CacheLifetime describe_cache(CacheLifetimeQuery query) const noexcept override {
        return assembly::builtin_cache_lifetime(transfer::move(query));
    }

    ServiceBinding bind(EndpointConfig config, IoPorts ports, std::unique_ptr<ShapeFactory> shape,
                        StrategyAccess strategy) noexcept override {
        if (!shape || config.model_id.empty() || config.base_url.empty())
            return {{RegistryCode::invalid_identity}};
        if (config.shape.value != "gemini_interactions")
            return {{RegistryCode::bind_refused}};
        auto store = config.model_options.find("store");
        if (store == config.model_options.end() || !store->is_boolean() || !store->get<bool>())
            return {{RegistryCode::bind_refused}};
        static const InteractionFactory factory;
        ContinuationFactory const* factory_view = &factory;
        static const auto factory_root = lease::access::make_ro(*factory_view);
        config.strategy.emplace(transfer::move(strategy));
        config.continuation.emplace(factory_root);
        return api_key::bind(transfer::move(config), transfer::move(ports), transfer::move(shape));
    }
};
ModelAssembler* create() noexcept {
    return storage::try_owner<GeminiAssembler>().release();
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
                                                "gemini_assembly", create, destroy};
    return &descriptor;
}
