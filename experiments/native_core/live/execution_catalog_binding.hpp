#pragma once
#include "discovery_catalog.hpp"
#include "frozen_surface.hpp"
namespace portal::pal_live {
class FrozenToolSurface {
  const ::pal::native_v1::execution::FrozenSurface surface_;

public:
  explicit FrozenToolSurface(::pal::native_v1::execution::SurfaceManifest manifest) : surface_(std::move(manifest)) {}
  ::pal::native_v1::execution::SurfaceReceipt status() const { return surface_.status(); }
  ::pal::native_v1::execution::SurfaceReceipt validate(::pal::native_v1::execution::SurfaceManifest manifest) const {
    return surface_.validate(std::move(manifest));
  }
  ::pal::native_v1::execution::CatalogBatch contracts() const {
    using namespace ::pal::native_v1::execution;
    if(surface_.status().code != SurfaceCode::ok) return {CatalogCode::invalid_manifest, {}};
    return {CatalogCode::ok, surface_.contracts()};
  }
};
class ExecutionCatalog {
  const ::pal::native_v1::execution::DiscoveryCatalog catalog_;

public:
  explicit ExecutionCatalog(::pal::native_v1::execution::CatalogManifest manifest) : catalog_(std::move(manifest)) {}
  ::pal::native_v1::execution::CatalogBuild build_receipt() const noexcept { return catalog_.build_receipt(); }
  ::pal::native_v1::execution::CatalogSelection select(::pal::native_v1::execution::CatalogQuery query) const { return catalog_.select(std::move(query)); }
  ::pal::native_v1::execution::CatalogPayload payload(std::string const& alias, int kind) const { return catalog_.payload(alias, kind); }
  ::pal::native_v1::execution::CatalogBatch provider_batch() const { return catalog_.provider_batch(); }
};
}
