#include "discovery_catalog.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native discovery catalog driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution;
void check(bool value) {
  if(!value) {
    std::cerr << "native discovery catalog contract failed\n";
    std::abort();
  }
}
CatalogRow row(std::string alias, std::string domain, std::string provider) {
  return {alias, alias, domain, "operation", "tools", "mod", {"z", "a", "a"}, "search", provider, "contract"};
}
int main() {
  DiscoveryCatalog catalog({8, {row("z", "shell", ""), row("a", "file", "provider")}, "{}"});
  check(catalog.build_receipt().code == CatalogCode::ok && catalog.build_receipt().generation == 8);
  auto all = catalog.select({"", "", "", "", "z", {}});
  check(all.selected == std::vector<std::string>{"a", "z"} && all.domains == std::vector<std::string>{"file", "shell"} && all.exact_alias == "z");
  auto excluded = catalog.select({"file", "", "", "", "z", {"a", "a", "z"}});
  check(excluded.selected == std::vector<std::string>{"a"} && excluded.exact_alias == "z");
  check(catalog.select({"file", "", "", "", "", {"unknown"}}).selected.empty());
  check(catalog.payload("z", 2).code == CatalogCode::missing);
  check(catalog.payload("z", 3).value == "contract");
  check(catalog.payload("", 4).value == "{}" && catalog.payload("a", 4).code == CatalogCode::invalid_request);
  check(catalog.payload("a", 9).code == CatalogCode::invalid_request);
  check(catalog.provider_batch().values == std::vector<std::string>{"provider"});
  DiscoveryCatalog invalid({9, {row("a", "file", ""), row("a", "file", "")}, "{}"});
  check(invalid.build_receipt().code == CatalogCode::invalid_manifest && invalid.select({}).code == CatalogCode::invalid_manifest);
  check(invalid.payload("a", 1).code == CatalogCode::invalid_manifest && invalid.provider_batch().values.empty());
}
