#pragma once
#include "pal_native/model_service.hpp"
#include "pal_native/model_registry_status.hpp"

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
