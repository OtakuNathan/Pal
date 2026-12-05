#include "search_rank.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native rank driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution;
using namespace pal::native_v1::execution::search;
void check(bool value) {
    if (!value) {
        std::cerr << "native rank contract failed\n";
        std::abort();
    }
}
Record sample(std::string alias) {
    return {alias,
            alias,
            "fixture",
            {"inspect", "fixture"},
            {"inspect"},
            {"status"},
            {"status"},
            {"status"},
            {"inspect", "status"},
            {"inspect"},
            {"inspect", "status"},
            {"diagnostic", "status"},
            {{{"inspect"}, {"detail"}, {"detail"}}},
            {{{"diagnostic", "status"}, {"diagnostic"}}}};
}
int main() {
    Policy policy{{"a", "the"},
                  {"inspect"},
                  {"current"},
                  {"inspect"},
                  {"status"},
                  {"fixture"},
                  {"not", "never", "without"},
                  {{"read", "view"}}};
    Index index({3, policy, {sample("inspect_fixture"), sample("inspect_other")}});
    check(index.build_receipt().generation == 3 && index.build_receipt().code == CatalogCode::ok);
    auto exact = index.keywords({"inspect_fixture",
                                 "inspect_fixture",
                                 "",
                                 {},
                                 {"inspect", "fixture"},
                                 {"inspect_fixture", "inspect_other"}});
    check(exact.rows.size() == 2 && exact.rows.front().alias == "inspect_fixture" &&
          exact.rows.front().tier == 6);
    auto conditional = index.keywords(
        {"inspect detail", "inspect detail", "", {}, {"inspect", "detail"}, {"inspect_fixture"}});
    check(!conditional.rows.empty() && conditional.rows.front().tier >= 3);
    check(
        index.keywords({"detail", "detail", "", {}, {"detail"}, {"inspect_fixture"}}).rows.empty());
    check(
        index.domain({"status", "status", "fixture", {"fixture"}, {"status"}, {"inspect_fixture"}})
            .rows.size() == 1);
    check(index
              .domain({"inspect_other",
                       "inspect_other",
                       "fixture",
                       {"fixture"},
                       {"inspect", "other"},
                       {"inspect_fixture"}})
              .rows.empty());
    check(index.keywords({"bad", "bad", "", {}, {"bad"}, {"missing"}}).code ==
          CatalogCode::invalid_request);
    check(one_edit("abcd", "abdc") && one_edit("你好世界", "你好世间") &&
          !one_edit("你好", "你们"));
    Index invalid({4, policy, {sample("same"), sample("same")}});
    check(invalid.build_receipt().code == CatalogCode::invalid_manifest);
}
