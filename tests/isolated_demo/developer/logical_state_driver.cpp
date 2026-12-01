#include "logical_state.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native logical state driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution::logical;
void check(bool value) {
  if(!value) {
    std::cerr << "native logical state contract failed\n";
    std::abort();
  }
}
int main() {
  StorePool pool;
  auto first = pool.create(), second = pool.create();
  check(first.code == Code::ok && second.code == Code::ok && first.value != second.value);
  auto run = [&](auto fn) {
    using R = decltype(fn(std::declval<Store&>()));
    return pool.apply<R>(first.value, std::move(fn));
  };
  auto begin = run([](Store& s) { return s.begin({"lifetime", "input", 5}); });
  check(begin.code == Code::ok && begin.value.turn == 1);
  check(run([](Store& s) { return s.begin({"lifetime", "input", 5}); }).value.turn == 1);
  Delivery part{"r1", "file", "d", 1, {{1, 1, 0, 3, 6}}, false, false, "read", "", {}, {}};
  check(run([&](Store& s) { return s.record({"lifetime", part}); }).code == Code::ok);
  auto grant1 = run([](Store& s) { return s.file_grant({{"lifetime", "file", "d"}, {}}); });
  check(grant1.value && grant1.value->covered.empty() && !grant1.value->fragments.empty());
  part.result_id = "r2";
  part.spans = {{1, 1, 3, 6, 6}};
  check(run([&](Store& s) { return s.record({"lifetime", part}); }).code == Code::ok);
  auto full = run([](Store& s) { return s.file_grant({{"lifetime", "file", "d"}, {}}); });
  check(full.value && complete(full.value->covered, 1));
  auto detached = run([](Store& s) { return s.prepare(s.bundle().value); });
  check(detached.code == Code::ok);
  check(run([](Store& s) { return s.begin({"lifetime", "next", 5}); }).value.turn == 2);
  check(run([&](Store& s) { return s.install(detached.value); }).code == Code::stale);
  check(run([](Store& s) { return s.retire_session("lifetime"); }).code == Code::ok);
  check(run([](Store& s) { return s.begin({"lifetime", "late", 5}); }).code == Code::retired);
  check(run([](Store& s) { return s.file_grant({{"lifetime", "file", "d"}, {}}); }).value == std::nullopt);
  check(run([](Store& s) { return s.set_snapshot({{"lifetime", "file", "d"}, 1, true, SnapshotSource::delivery}); }).code == Code::retired);
  check(pool.retire(first.value).code == Code::ok);
  check(run([](Store& s) { return s.context("lifetime"); }).code == Code::missing);
  check(pool.close_all() == Code::ok);
}
