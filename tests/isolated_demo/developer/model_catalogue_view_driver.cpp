#include "endpoint_configuration_service.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error "Catalogue view must compile without exceptions"
#endif
namespace m = pal::native_v1::model;

m::HostEndpointFacts endpoint(std::string id, std::string shape, std::string model) {
  m::HostEndpointFacts result{id, "digest-" + id, "origin-" + id};
  result.replay_policy = m::replay::Policy{{std::move(shape), std::move(id), std::move(model)}, result.replay_origin, {}, {}, {}, false};
  return result;
}
int main() {
  m::EndpointConfigurationService owner(1);
  auto a = endpoint("a", "fixture-shape", "first");
  auto b = endpoint("b", "other-shape", "second");
  auto pending = owner.prepare({0, {b, a}});
  auto empty = owner.catalogue_view({0}, "a");
  if(empty.code != m::HostCatalogCode::ok || empty.selected != "a" || empty.effective || !empty.entries.empty()) return 1;
  auto committed = owner.commit(std::move(pending));
  if(committed.code != m::HostCatalogCode::ok || committed.generation != 1) return 2;
  auto view = owner.catalogue_view({1}, "a");
  if(view.code != m::HostCatalogCode::ok || view.selected != "a" || view.effective != "a" || view.entries.size() != 2 || view.entries[0].endpoint != "b" ||
     view.entries[0].model != "second" || view.entries[0].shape != "other-shape" || view.entries[1].endpoint != "a" || view.entries[1].model != "first")
    return 3;
  auto stale = owner.catalogue_view({0}, "a");
  if(stale.code != m::HostCatalogCode::stale || stale.selected || stale.effective || !stale.entries.empty()) return 4;
  auto invalid = owner.prepare({1, {a, a}});
  if(invalid.receipt.code != m::HostCatalogCode::invalid || owner.catalogue_view({1}, "a").entries.size() != 2) return 5;
  auto retired = owner.commit(owner.prepare({1, {b}}));
  auto missing = owner.catalogue_view({2}, "a");
  if(retired.code != m::HostCatalogCode::ok || missing.code != m::HostCatalogCode::ok || missing.selected != "a" || missing.effective ||
     missing.entries.size() != 1 || missing.entries[0].endpoint != "b")
    return 6;
  auto none = owner.catalogue_view({2}, std::nullopt);
  if(none.code != m::HostCatalogCode::ok || none.selected || none.effective || none.entries.size() != 1) return 7;
}
