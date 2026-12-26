#include "file_text.hpp"
#include <cstdio>
#include <cstdlib>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Text planner must compile with exceptions disabled"
#endif
namespace text = pal::native_v1::execution::file_text;
#define CHECK(x)                                                                                                                                               \
  do {                                                                                                                                                         \
    if(!(x)) {                                                                                                                                                 \
      std::fprintf(stderr, "text planner %d: %s\n", __LINE__, #x);                                                                                             \
      std::abort();                                                                                                                                            \
    }                                                                                                                                                          \
  } while(false)
int main() {
  text::Request request{0, "source", {"a\nb\n"}, {"a\nc\n"}};
  text::Result result;
  CHECK(text::compute(&request, &result));
  CHECK(text::view(&result.patch) == "--- source\n+++ source\n@@ -1,2 +1,2 @@\n a\n-b\n+c\n");
  CHECK(result.total == 2 && text::view(&result.content) == "a\nc\n");
  request = {1, "source", {"a\nb\nc\n"}, {}, false, {{2, 2}}, {{{"b\n"}, {""}, false, true}}};
  result = {};
  CHECK(text::compute(&request, &result));
  CHECK(result.failures.data[0].error == text::Error::none && result.match_count == 1);
  CHECK(result.standalone.size == 0 && text::view(&result.content) == "a\nc\n");
  request.full = true;
  result = {};
  CHECK(text::compute(&request, &result));
  CHECK(text::view(&result.content) == "a\nc\n" && result.match_count == 1 && result.standalone.items()[0] == text::Range(2, 2));
  CHECK(result.inherited.size == 1 && result.inherited.items()[0] == text::Range(1, 1));
  request = {1, "source", {"aaa"}, {}, true, {}, {{{"aa"}, {"x"}, true, true}}};
  result = {};
  CHECK(text::compute(&request, &result));
  CHECK(result.failures.data[0].error == text::Error::overlap && result.match_count == 0);
  request = {1, "source", {"ab"}, {}, true, {}, {{{"a"}, {"ab"}, false, true}, {{"b"}, {""}, false, true}}};
  result = {};
  CHECK(text::compute(&request, &result));
  CHECK(result.failures.data[0].error == text::Error::no_change && result.failures.data[1].error == text::Error::no_change);
  request = {0, "source", {"valid"}, {"\xc0\xaf"}};
  result = {};
  CHECK(text::compute(&request, &result));
  CHECK(result.stage == pal::native_v1::execution::file_io::Stage::invalid && !result.content.size && !result.patch.size);
}
