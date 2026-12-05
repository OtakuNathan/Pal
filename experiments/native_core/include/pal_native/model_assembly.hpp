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
    if(value) destroy(value);
  }
};
using OwnedService = std::unique_ptr<Service, ServiceDestroy>;
using ServiceBinding = RegistryValue<OwnedService>;

// Factories consume configuration and IO capabilities by value. There is no
// templated composition or provider-name dispatch in the resident.
class ShapeFactory {
public:
  virtual ServiceBinding bind(EndpointConfig, IoPorts) noexcept = 0;
  virtual ~ShapeFactory() = default;
};
class ModelAssembler {
public:
  virtual ServiceBinding bind(EndpointConfig, IoPorts, std::unique_ptr<ShapeFactory>, StrategyAccess) noexcept = 0;
  // Generic fallback is explicit; model images may override the typed
  // descriptor with their route-specific cache lifetime and billing terms.
  virtual CacheLifetime describe_cache(CacheLifetimeQuery query) const noexcept { return reminder_lifetime(std::move(query)); }
  virtual BindingPolicy describe_binding(BindingPolicyQuery) const noexcept {
    BindingPolicy refused;
    refused.diagnostic = "model image did not declare endpoint binding policy";
    return refused;
  }
  virtual ~ModelAssembler() = default;
};

// A model image can be independently replaced without rebuilding the shape.
// Its assembly object is construction-only; returned services retain the
// actual runtime state, and the registry pins the executable images.
struct ModelAssemblyV1 {
  std::uint32_t version;
  std::size_t size;
  char const* identity;
  ModelAssembler* (*create)() noexcept;
  void (*destroy)(ModelAssembler*) noexcept;
};
using AssemblyEntry = ModelAssemblyV1 const* (*)() noexcept;
}
