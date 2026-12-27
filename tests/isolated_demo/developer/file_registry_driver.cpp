#include "file_registry.hpp"
#include <cstdio>
#include <cstdlib>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "File registry reducer must compile with exceptions disabled"
#endif
namespace files = pal::native_v1::execution::file_registry;
namespace logical = pal::native_v1::execution::logical;
using pal::native_v1::execution::OwnerCell;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "file registry %d: %s\n", __LINE__, #x);                          \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
int main() {
    OwnerCell<files::Registry> registry;
    logical::StorePool pool;
    auto sync = [&](files::Sync request) {
        return registry.write(
            [&](files::Registry& value) { return value.sync(pool, std::move(request)); });
    };
    auto begin = [&](files::Begin request) {
        return registry.write(
            [&](files::Registry& value) { return value.begin(pool, std::move(request)); });
    };
    auto finish = [&](files::Finish request) {
        return registry.write(
            [&](files::Registry& value) { return value.finish(std::move(request)); });
    };
    auto close = [&] {
        return registry.write([&](files::Registry& value) { return value.close(pool); });
    };
    CHECK(registry.write([](files::Registry& value) { return value.configure(2); }).value ==
          files::Error::none);
    CHECK(begin({"scope", 0, "before-sync", "read"}).value.error == files::Error::revision);
    CHECK(sync({"scope", 0, "initial", {}, {"read"}, false, {}}).value == files::Error::none);
    CHECK(sync({"scope", 0, "initial", {}, {"read"}, false, {}}).value == files::Error::none);
    CHECK(sync({"scope", 0, "conflict", {}, {}, false, {}}).value == files::Error::conflict);
    auto reading = begin({"scope", 0, "read", "read"});
    CHECK(reading.code == logical::Code::ok && reading.value.error == files::Error::none &&
          reading.value.ticket);
    CHECK(begin({"scope", 0, "other", "write"}).value.error == files::Error::busy);
    CHECK(sync({"scope", 1, "blocked", {}, {}, false, {}}).value == files::Error::busy);
    CHECK(close().value == files::Error::busy);
    CHECK(finish({"scope", reading.value.ticket + 1, {}}).value == files::Error::ticket);
    logical::Delivery original{"",     "file", "digest", 1, {{1, 1, 0, 8, 8}}, false, false,
                               "read", "",     {},       {}};
    CHECK(finish({"scope", reading.value.ticket, original}).value == files::Error::none);
    CHECK(finish({"scope", reading.value.ticket, original}).value == files::Error::ticket);
    CHECK(begin({"scope", 0, "read", "read"}).value.error == files::Error::already);
    auto forged = original;
    forged.spans.front().visible_end = 9;
    CHECK(sync({"scope", 1, "forged", {{"result", "read", "identity", forged}}, {}, false, {}})
              .value == files::Error::span);
    CHECK(pool.inspect<logical::Receipt<logical::StateData>>(
                  {3}, [](logical::Store const& value) { return value.snapshot(); })
              .code == logical::Code::missing);
    CHECK(begin({"scope", 1, "wrong-revision", "edit"}).value.error == files::Error::revision);
    CHECK(sync({"scope", 1, "committed", {{"result", "read", "identity", original}}, {}, false, {}})
              .value == files::Error::none);
    auto editing = begin({"scope", 1, "edit", "edit"});
    CHECK(editing.value.error == files::Error::none);
    CHECK(pool.inspect<logical::Receipt<logical::StateData>>(
                  reading.value.store, [](logical::Store const& value) { return value.snapshot(); })
              .code == logical::Code::missing);
    auto grant = pool.inspect<logical::Receipt<std::optional<logical::Grant>>>(
        editing.value.store, [](logical::Store const& value) {
            return value.file_grant({{"scope", "file", "digest"}, {}});
        });
    CHECK(grant.code == logical::Code::ok && grant.value &&
          grant.value->covered == logical::Ranges({{1, 1}}));
    CHECK(finish({"scope", editing.value.ticket, {}}).value == files::Error::none);
    CHECK(sync({"scope",
                2,
                "changed",
                {{"result", "read", "changed-identity", original}},
                {},
                false,
                {}})
              .value == files::Error::immutable);
    CHECK(sync({"scope", 2, "retire", {}, {}, false, {}}).value == files::Error::none);
    CHECK(sync({"scope", 3, "revive", {{"result", "read", "identity", original}}, {}, false, {}})
              .value == files::Error::retired);
    CHECK(begin({"scope", 2, "read", "read"}).value.error == files::Error::already);
    CHECK(sync({"scope", 3, "seal", {}, {}, true, {}}).value == files::Error::none);
    CHECK(sync({"scope", 3, "seal", {}, {}, true, {}}).value == files::Error::none);
    CHECK(begin({"scope", 3, "late", "read"}).value.error == files::Error::revision);
    CHECK(sync({"two", 0, "two", {}, {}, false, {}}).value == files::Error::none);
    CHECK(sync({"three", 0, "three", {}, {}, false, {}}).value == files::Error::capacity);
    CHECK(close().value == files::Error::none);
    CHECK(sync({"new", 0, "new", {}, {}, false, {}}).value == files::Error::closed);
    CHECK(close().value == files::Error::none);
    CHECK(pool.close_all() == logical::Code::ok);
}
