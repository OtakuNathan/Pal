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
using pal::native_v1::execution::OwnerCell;
struct EscapeRead {
  int const& operator()(int const& x) const { return x; }
};
struct EscapePointer {
  int* operator()(int& x) const { return &x; }
};
struct ReadValue {
  int operator()(int const& x) const { return x; }
};
struct WriteValue {
  int operator()(int& x) const { return ++x; }
};
template <class C, class F>
concept CanRead = requires(C& c, F fn) { c.read(fn); };
template <class C, class F>
concept CanWrite = requires(C& c, F fn) { c.write(fn); };
static_assert(CanRead<OwnerCell<int>, ReadValue>);
static_assert(CanWrite<OwnerCell<int>, WriteValue>);
static_assert(!CanRead<OwnerCell<int>, EscapeRead>);
static_assert(!CanWrite<OwnerCell<int>, EscapePointer>);
static_assert(!std::is_move_constructible_v<OwnerCell<int>>);
struct LeakScopedPointer {
  auto operator()(auto scoped) const { return scoped.get(); }
};
template <class C, class F>
concept CanInspect = requires(C const& c, F fn) { c.inspect(fn); };
template <class C, class F>
concept CanModify = requires(C& c, F fn) { c.modify(fn); };
static_assert(!CanInspect<OwnerCell<int>, LeakScopedPointer>);
static_assert(!CanModify<OwnerCell<int>, LeakScopedPointer>);
int main() {
  OwnerCell<int> cell(4);
  check(cell.read(ReadValue{}) == 4);
  check(cell.write(WriteValue{}) == 5);
  check(cell.read(ReadValue{}) == 5);
  check(cell.inspect([](auto view) {
    static_assert(!std::is_copy_constructible_v<decltype(view)> && !std::is_move_constructible_v<decltype(view)>);
    static_assert(std::is_same_v<decltype(view.get()), int const*>);
    return *view.get();
  }) == 5);
  check(cell.modify([](auto view) {
    static_assert(!std::is_copy_constructible_v<decltype(view)> && !std::is_move_constructible_v<decltype(view)>);
    return ++*view.get();
  }) == 6);
  check(cell.read(ReadValue{}) == 6);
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
  check(full.value && complete(&full.value->covered, 1));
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
