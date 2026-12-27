#include "file_read.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Read algorithms must compile with exceptions disabled"
#endif
namespace reader = pal::native_v1::execution::file_read;
namespace logical = pal::native_v1::execution::logical;
using pal::native_v1::execution::OwnerCell;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "file read %d: %s\n", __LINE__, #x);                              \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
int main() {
    auto pattern = (std::filesystem::temp_directory_path() / "pal-read-XXXXXX").string();
    uv_fs_t directory{};
    CHECK(uv_fs_mkdtemp(nullptr, &directory, pattern.c_str(), nullptr) == 0);
    const std::filesystem::path root(directory.path);
    uv_fs_req_cleanup(&directory);
    const auto path = root / "source";
    OwnerCell<logical::Store> owner;
    CHECK(owner.write([](logical::Store& value) { return value.begin({"scope", "input", 5}); })
              .code == logical::Code::ok);
    auto request = [&](bool defer = false) {
        return reader::Request{{1}, {path.string()}, path.string(), "scope", "1", {},
                               {},  {{"1", "2000"}}, false,         defer};
    };
    auto write = [&](std::string const& text) {
        std::ofstream file(path, std::ios::binary);
        file.write(text.data(), text.size());
        CHECK(file.good());
    };
    auto prepare = [&](reader::Request request) {
        reader::Source source(std::move(request));
        reader::observe(&source);
        CHECK(source.failure == reader::Failure::none);
        CHECK(source.flow.dispatch<reader::Flow::Event::Observe>());
        auto grant = owner.read(
            [&](logical::Store const& store) { return reader::authorize(&store, &source); });
        CHECK(grant.code == logical::Code::ok &&
              source.flow.dispatch<reader::Flow::Event::Authorize>());
        reader::Result result({std::move(grant.value), std::move(source)});
        CHECK(result.source.flow.dispatch<reader::Flow::Event::Render>());
        CHECK(reader::render(&result) &&
              result.source.flow.dispatch<reader::Flow::Event::Complete>());
        return result;
    };
    write("abc");
    auto result = prepare(request());
    CHECK(std::string_view(result.source.digest.data(), 64) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(std::string_view(result.text.bytes.get(), result.text.size) == "     1\tabc");
    CHECK(result.spans.size == 1 && result.spans.data[0][6] == 10);
    CHECK(
        owner.write([&](logical::Store& store) { return reader::publish(&store, &result); }).code ==
        logical::Code::ok);
    CHECK(!owner
               .read([&](logical::Store const& store) {
                   return store.file_grant({{"scope", path.string(), ""}, {}});
               })
               .value);
    write("\xef\xbb\xbf"
          "你好\r\n😀\n");
    result = prepare(request());
    CHECK(result.source.total == 2 && result.spans.size == 2 && result.spans.data[0][6] == 9 &&
          result.spans.data[1][6] == 8);
    const auto before = owner.read([](logical::Store const& store) { return store.revision(); });
    CHECK(owner.write([](logical::Store& store) { return store.begin({"scope", "later", 5}); })
              .code == logical::Code::ok);
    CHECK(owner.read([](logical::Store const& store) { return store.revision(); }) > before);
    CHECK(
        owner.write([&](logical::Store& store) { return reader::publish(&store, &result); }).code ==
        logical::Code::stale);
    auto huge = request();
    huge.blocks = {{"100000000000000000000000000000000000000000000000000000", "3"}};
    result = prepare(std::move(huge));
    CHECK(result.view == reader::View::beyond && result.source.blocks.data[0].beyond);
    write("");
    result = prepare(request());
    CHECK(result.view == reader::View::empty && result.source.total == 0 && result.source.full &&
          result.spans.size == 0);
    write("\xc0\xaf");
    reader::Source invalid(request());
    reader::observe(&invalid);
    CHECK(invalid.failure == reader::Failure::io &&
          invalid.io.stage == pal::native_v1::execution::file_io::Stage::encoding);
    auto bad = request();
    bad.blocks[0].offset = "0";
    reader::Source invalid_bounds(std::move(bad));
    reader::observe(&invalid_bounds);
    CHECK(invalid_bounds.failure == reader::Failure::invalid &&
          invalid_bounds.flow.state() == reader::Flow::State::Refused);
    std::error_code cleanup;
    std::filesystem::remove_all(root, cleanup);
    CHECK(!cleanup);
}
