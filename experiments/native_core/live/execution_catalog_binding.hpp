#pragma once
#include "discovery_catalog.hpp"
namespace portal::pal_live {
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
