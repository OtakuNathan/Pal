#include "file_commit.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "CAS backend fixture must compile with exceptions disabled"
#endif
namespace cas = pal::native_v1::execution::file_commit;
namespace fs = std::filesystem;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "file commit %d: %s\n", __LINE__, #x);                            \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
cas::Result run(cas::Request request) {
    pal::native_v1::execution::OwnerCell<cas::State> owner(std::move(request));
    return owner.write([](cas::State& state) {
        CHECK(state.phase.dispatch<cas::Phase::Event::Queue>());
        cas::perform(&state);
        CHECK(state.phase.state() == cas::Phase::State::Ready);
        CHECK(state.phase.dispatch<cas::Phase::Event::Join>());
        return state.result;
    });
}
std::string read(fs::path const& path) {
    std::ifstream input(path, std::ios::binary);
    CHECK(input.good());
    return {std::istreambuf_iterator<char>(input), {}};
}
void write(fs::path const& path, std::string const& content) {
    std::ofstream output(path, std::ios::binary);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    CHECK(output.good());
}
int main() {
    auto pattern = cas::path_bytes(fs::temp_directory_path() / "pal-cas-test-XXXXXX");
    uv_fs_t directory{};
    CHECK(uv_fs_mkdtemp(nullptr, &directory, pattern.c_str(), nullptr) == 0);
    const fs::path root = cas::native_path(directory.path);
    uv_fs_req_cleanup(&directory);
    auto request = [&](fs::path path, std::optional<std::string> expected, std::string replacement,
                       bool parents = false) {
        cas::Request result{{cas::path_bytes(path)},
                            {cas::path_bytes(root / "locks")},
                            7,
                            {},
                            {std::move(replacement)},
                            parents};
        if (expected)
            result.expected = cas::Bytes{std::move(*expected)};
        return result;
    };
    auto path = root / "file";
    auto result = run(request(path, {}, "first\r\n"));
    CHECK(result.stage == cas::Stage::none && result.applied && read(path) == "first\r\n");
#ifndef _WIN32
    CHECK(result.directory_synced);
    CHECK(::chmod(path.c_str(), 0751) == 0);
#endif
    std::string unicode = "\xef\xbb\xbf"
                          "你好\r\n";
    result = run(request(path, "first\r\n", unicode));
    CHECK(result.stage == cas::Stage::none && result.applied && read(path) == unicode);
#ifndef _WIN32
    struct stat mode{};
    CHECK(::stat(path.c_str(), &mode) == 0 && (mode.st_mode & 07777) == 0751);
#endif
    for (auto [expected, stage] :
         {std::pair{"stale", cas::Stage::changed}, {"", cas::Stage::changed}}) {
        result = run(request(path, expected, "wrong"));
        CHECK(result.stage == stage && !result.applied && read(path) == unicode);
    }
    CHECK(run(request(path, {}, "wrong")).stage == cas::Stage::appeared);
    CHECK(run(request(root / "absent", "old", "wrong")).stage == cas::Stage::disappeared);
    CHECK(run(request(root / "locks", "old", "wrong")).stage == cas::Stage::disappeared);
    write(path, std::string("\xc0\xaf", 2));
    CHECK(run(request(path, "old", "wrong")).stage == cas::Stage::unreadable);
    CHECK(read(path) == std::string("\xc0\xaf", 2));
    // Split a four-byte UTF-8 sequence across the native 64 KiB read boundary.
    std::string large(65535, 'x');
    large += "\xf0\x9f\x98\x80\r\n";
    write(path, large);
    CHECK(run(request(path, large, "small")).stage == cas::Stage::none && read(path) == "small");
    CHECK(run(request(root / "missing" / "child", {}, "new")).stage == cas::Stage::parent_kind);
    CHECK(run(request(root / "missing" / "child", {}, "new", true)).stage == cas::Stage::none);
    CHECK(read(root / "missing" / "child") == "new");
    result = run(request(path / "child", {}, "wrong", true));
    CHECK(result.stage == cas::Stage::parent_create && result.uv_error == UV_EEXIST);
    result = run(request(path / "nested" / "child", {}, "wrong", true));
    CHECK(result.stage == cas::Stage::parent_create && result.uv_error == UV_ENOTDIR);
    CHECK(run(request("relative", {}, "wrong")).stage == cas::Stage::invalid);
    auto invalid = request(path, "small", "wrong");
    invalid.bucket = 256;
    CHECK(run(std::move(invalid)).stage == cas::Stage::invalid);
    invalid = request(path, "small", "wrong");
    invalid.path.value += std::string(1, '\0');
    CHECK(run(std::move(invalid)).stage == cas::Stage::invalid);
#ifndef _WIN32
    auto raw_name = root / std::string("name-\xff", 6);
    CHECK(run(request(raw_name, {}, "raw-name")).stage == cas::Stage::none &&
          read(raw_name) == "raw-name");
    // Cooperating processes must arbitrate the preimage under the same OS lock.
    // No FF/libuv worker thread exists in this pure synchronous driver.
    write(path, "before");
    int barrier[2];
    CHECK(::pipe(barrier) == 0);
    pid_t children[2];
    for (unsigned index = 0; index != 2; ++index) {
        children[index] = ::fork();
        CHECK(children[index] >= 0);
        if (children[index] == 0) {
            CHECK(::close(barrier[1]) == 0);
            char go;
            CHECK(::read(barrier[0], &go, 1) == 1);
            CHECK(::close(barrier[0]) == 0);
            auto receipt = run(request(path, "before", index ? "second" : "first"));
            CHECK(receipt.stage == cas::Stage::none || receipt.stage == cas::Stage::changed);
            ::_exit(receipt.stage == cas::Stage::none ? 0 : 1);
        }
    }
    CHECK(::close(barrier[0]) == 0);
    CHECK(::write(barrier[1], "go", 2) == 2);
    CHECK(::close(barrier[1]) == 0);
    unsigned winners = 0;
    for (auto child : children) {
        int status;
        CHECK(::waitpid(child, &status, 0) == child && WIFEXITED(status));
        CHECK(WEXITSTATUS(status) <= 1);
        winners += WEXITSTATUS(status) == 0;
    }
    CHECK(winners == 1 && (read(path) == "first" || read(path) == "second"));
#endif
    for (auto const& entry : fs::recursive_directory_iterator(root))
        CHECK(entry.path().filename().string().find(".pal-") == std::string::npos);
    std::error_code cleanup;
    fs::remove_all(root, cleanup);
    CHECK(!cleanup);
}
