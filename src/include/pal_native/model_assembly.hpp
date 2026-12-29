#pragma once
#include "pal_native/model_service.hpp"
#include "pal_native/model_registry_status.hpp"
#include "pal_native/model_cache_lifetime.hpp"
#include "pal_native/model_binding_policy.hpp"

namespace pal::native_v1::model {
// A component returns an owned service. The enclosing registry generation
// pins all participating images until this service and its operations join.
struct ServiceDestroy {
    void (*destroy)(Service*) noexcept = nullptr;
    void operator()(Service* value) const noexcept {
        if (value)
            destroy(value);
    }
};
using OwnedService = std::unique_ptr<Service, ServiceDestroy>;
using ServiceBinding = RegistryValue<OwnedService>;
using PreparedAccessSelection =
    std::variant<AccessSelectionResult, lane::Invocation<AccessSelectionResult>>;

// Factories consume configuration and IO capabilities by value. There is no
// templated composition or provider-name dispatch in the resident.
class ShapeFactory final {
    ModuleV1 const* descriptor_;

  public:
    explicit ShapeFactory(ModuleV1 const* descriptor) noexcept : descriptor_(descriptor) {}
    ShapeFactory(ShapeFactory const&) = delete;
    ShapeFactory(ShapeFactory&& other) noexcept
        : descriptor_(std::exchange(other.descriptor_, nullptr)) {}
    explicit operator bool() const noexcept {
        return descriptor_ != nullptr;
    }
    ServiceBinding bind(EndpointConfig config, IoPorts ports) && noexcept {
        auto descriptor = std::exchange(descriptor_, nullptr);
        if (!descriptor || descriptor->version != module_abi ||
            descriptor->size != sizeof(ModuleV1) || !descriptor->shape_id || !descriptor->create ||
            !descriptor->destroy || config.shape.value != descriptor->shape_id)
            return {{RegistryCode::abi_mismatch}};
        auto* service = descriptor->create(transfer::move(config), transfer::move(ports));
        if (!service)
            return {{RegistryCode::bind_refused}};
        return {{}, OwnedService(service, ServiceDestroy{descriptor->destroy})};
    }
};

inline PreparedAccessSelection key_or_local_selection(ColdAccessSelection input, IoPorts) noexcept {
    if (input.auth == "api_key_ref" || input.auth == "local_provider_auth")
        return AccessSelectionResult(AccessSelectionDisposition::not_applicable);
    return AccessSelectionResult(Failure{FailureKind::unsupported,
                                         Extent::not_submitted,
                                         "model image has no access selection policy",
                                         {}});
}

// The registry pins this immutable descriptor. Per-endpoint state belongs to
// the service returned by bind. Describing a policy allocates no assembler.
struct ModelAssemblyV1 {
    std::uint32_t version;
    std::size_t size;
    char const* identity;
    ServiceBinding (*bind)(EndpointConfig, IoPorts, ShapeFactory, StrategyAccess) noexcept;
    CacheLifetime (*describe_cache)(CacheLifetimeQuery) noexcept;
    BindingPolicy (*describe_binding)(BindingPolicyQuery) noexcept;
    PreparedAccessSelection (*on_user_selected)(ColdAccessSelection, IoPorts) noexcept;
};
using AssemblyEntry = ModelAssemblyV1 const* (*)() noexcept;
}
