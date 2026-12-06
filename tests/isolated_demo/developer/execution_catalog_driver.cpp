#include "discovery_catalog.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native discovery catalog driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution;
void check(bool value) {
    if (!value) {
        std::cerr << "native discovery catalog contract failed\n";
        std::abort();
    }
}
CatalogRow row(std::string alias, std::string domain, std::string provider) {
    return {alias, alias,           domain,   "operation", "tools",
            "mod", {"z", "a", "a"}, "search", provider,    "contract"};
}
bool word_alnum(std::uint32_t cp) noexcept {
    return cp == 0x4f60 || cp == 0x00e9 || cp == 0xb2;
}
void presentation_contract() {
    CatalogPresentationManifest manifest{
        {{"fixture",
          {"camera lens", "sensor a", "sensor b", "sensor c", "sensor d", "sensor e", "sensor f",
           "sensor g", "sensor h"},
          "描述",
          4}},
        {{"echo", "op_echo"},
         {"short", "op_e"},
         {"first", "op_ambiguous"},
         {"second", "op_ambiguous"}}};
    DiscoveryCatalog catalog({10,
                              {row("echo", "fixture", ""), row("first", "fixture", ""),
                               row("second", "fixture", ""), row("short", "fixture", "")},
                              "",
                              manifest});
    check(catalog.build_receipt().code == CatalogCode::ok);
    auto prompt = catalog.domain_prompt();
    check(prompt.code == CatalogCode::ok &&
          prompt.value.find("- fixture (also: camera lens, sensor a") != std::string::npos);
    check(prompt.value.find("sensor h") == std::string::npos &&
          prompt.value.find("描述") != std::string::npos);
    check(catalog.resolve_domain({"sensor h"}).value == "fixture");
    auto domains = catalog.domain_rows();
    check(domains.code == CatalogCode::ok && domains.rows.size() == 1 &&
          domains.rows[0].tool_count == 4);
    check(catalog.payload("", 4).code == CatalogCode::missing);
    check(catalog.resolve_domain({"other"}).value == "other");
    check(catalog.project_text({"call op_echo. xop_echo op_e op_ambiguous op_unknown"}, word_alnum)
              .replacement ==
          "call echo. xop_echo short [unavailable tool reference] [unavailable tool reference]");
    check(catalog.project_text({"你op_echoé 你op_unknowné 你 op_unknown 🙂op_unknown!"}, word_alnum)
              .replacement ==
          "你echoé 你op_unknowné 你 [unavailable tool reference] 🙂[unavailable tool reference]!");
    check(catalog.project_text({"op_echo"}, nullptr).code == CatalogCode::invalid_request);
    check(!catalog.project_text({"unchanged normal text"}, word_alnum).replacement);
    auto legacy = manifest;
    legacy.aliases[0].canonical = "legacy-path";
    DiscoveryCatalog ordered({11,
                              {row("echo", "fixture", ""), row("first", "fixture", ""),
                               row("second", "fixture", ""), row("short", "fixture", "")},
                              "",
                              legacy});
    check(ordered.project_text({"legacy-path op_e"}, word_alnum).replacement == "echo short");
    legacy.domains[0].aliases.push_back("fixture");
    DiscoveryCatalog bad({12,
                          {row("echo", "fixture", ""), row("first", "fixture", ""),
                           row("second", "fixture", ""), row("short", "fixture", "")},
                          "",
                          legacy});
    check(bad.build_receipt().code == CatalogCode::invalid_manifest);
    check(bad.domain_prompt().code == CatalogCode::invalid_manifest);
}
int main(int argc, char** argv) {
    presentation_contract();
    if (argc == 2 && std::string_view(argv[1]) == "--presentation")
        return 0;
    DiscoveryCatalog catalog({8, {row("z", "shell", ""), row("a", "file", "provider")}, "{}"});
    check(catalog.build_receipt().code == CatalogCode::ok &&
          catalog.build_receipt().generation == 8);
    auto all = catalog.select({"", "", "", "", "z", {}});
    check(all.selected == std::vector<std::string>{"a", "z"} &&
          all.domains == std::vector<std::string>{"file", "shell"} && all.exact_alias == "z");
    auto excluded = catalog.select({"file", "", "", "", "z", {"a", "a", "z"}});
    check(excluded.selected == std::vector<std::string>{"a"} && excluded.exact_alias == "z");
    check(catalog.select({"file", "", "", "", "", {"unknown"}}).selected.empty());
    check(catalog.payload("z", 2).code == CatalogCode::missing);
    check(catalog.payload("z", 3).value == "contract");
    check(catalog.payload("", 4).value == "{}" &&
          catalog.payload("a", 4).code == CatalogCode::invalid_request);
    check(catalog.payload("a", 9).code == CatalogCode::invalid_request);
    check(catalog.provider_batch().values == std::vector<std::string>{"provider"});
    DiscoveryCatalog invalid({9, {row("a", "file", ""), row("a", "file", "")}, "{}"});
    check(invalid.build_receipt().code == CatalogCode::invalid_manifest &&
          invalid.select({}).code == CatalogCode::invalid_manifest);
    check(invalid.payload("a", 1).code == CatalogCode::invalid_manifest &&
          invalid.provider_batch().values.empty());
}
