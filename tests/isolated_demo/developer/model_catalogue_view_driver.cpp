#include "endpoint_configuration_service.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error "Catalogue view must compile without exceptions"
#endif
namespace m = pal::native_v1::model;
namespace ir = pal::native_v1::ir;

m::HostEndpointFacts endpoint(std::string id, std::string shape, std::string model) {
  m::HostEndpointFacts result{id, "digest-" + id, "origin-" + id};
  result.replay_policy = m::replay::Policy{{std::move(shape), std::move(id), std::move(model)}, result.replay_origin, {}, {}, {}, false};
  return result;
}
int main() {
  m::EndpointConfigurationService owner(1);
  auto a = endpoint("a", "fixture-shape", "first");
  auto b = endpoint("b", "other-shape", "second");
  a.cache_declaration = m::HostCacheDeclaration{"fixture", "", ir::Json::object()};
  b.cache_declaration = m::HostCacheDeclaration{"fixture", "https://fixture.invalid",
      {{"enabled", false}, {"origin", "old"}, {"generation", "old"}, {"opaque", {{"wide", std::uint64_t(1) << 63}}}}};
  auto pending = owner.prepare({0, {b, a}});
  if(owner.cache_snapshot({0}).snapshot != "{}") return 8;
  auto empty = owner.catalogue_view({0}, "a");
  if(empty.code != m::HostCatalogCode::ok || empty.selected != "a" || empty.effective || !empty.entries.empty()) return 1;
  auto committed = owner.commit(std::move(pending));
  if(committed.code != m::HostCatalogCode::ok || committed.generation != 1) return 2;
  auto view = owner.catalogue_view({1}, "a");
  if(view.code != m::HostCatalogCode::ok || view.selected != "a" || view.effective != "a" || view.entries.size() != 2 || view.entries[0].endpoint != "b" ||
     view.entries[0].model != "second" || view.entries[0].shape != "other-shape" || view.entries[1].endpoint != "a" || view.entries[1].model != "first")
    return 3;
  auto cache = owner.cache_snapshot({1});
  auto parsed = ir::parse_json(cache.snapshot);
  if(cache.code != m::HostCatalogCode::ok || cache.generation != 1 || std::holds_alternative<ir::Error>(parsed)) return 9;
  auto policy = std::get<ir::Json>(std::move(parsed));
  if(policy.begin().key() != "b" || policy["a"]["policy"] != ir::Json{{"origin", "default"}, {"generation", "1"}} ||
     policy["b"]["policy"]["origin"] != "endpoint" || policy["b"]["policy"]["generation"] != "1" ||
     policy["b"]["policy"]["enabled"] != false || policy["b"]["policy"]["opaque"]["wide"] != (std::uint64_t(1) << 63))
    return 10;
  auto bad = a;
  bad.cache_declaration->options = ir::Json::array();
  if(owner.prepare({1, {bad}}).receipt.code != m::HostCatalogCode::invalid || owner.cache_snapshot({1}).snapshot != cache.snapshot) return 11;
  if(owner.cache_snapshot({0}).code != m::HostCatalogCode::stale) return 12;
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
  auto next = owner.cache_snapshot({2});
  auto value = ir::parse_json(next.snapshot);
  if(next.code != m::HostCatalogCode::ok || std::holds_alternative<ir::Error>(value)) return 13;
  auto snapshot = std::get<ir::Json>(std::move(value));
  if(snapshot.contains("a") || snapshot["b"]["policy"]["generation"] != "2") return 14;
  b.cache_declaration.reset();
  if(owner.commit(owner.prepare({2, {b}})).code != m::HostCatalogCode::ok || owner.cache_snapshot({3}).code != m::HostCatalogCode::invalid)
    return 15;
}
