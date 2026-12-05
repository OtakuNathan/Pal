#include "snapshot_file_io.hpp"
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native snapshot file driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution::snapshots;
using namespace pal::native_v1::execution::snapshots::files;
void check(bool value) {
    if (!value) {
        std::cerr << "snapshot physical effect contract failed\n";
        std::abort();
    }
}
std::string read(std::string path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
int main() {
    std::array<char, 32> scratch{};
    std::snprintf(scratch.data(), scratch.size(), "/tmp/pal-snapshot-XXXXXX");
    auto base = ::mkdtemp(scratch.data());
    check(base != nullptr);
    auto root = std::string(base) + "/data/result-snapshots";
    auto id = std::string(32, 'a');
    auto writer = OpenWriter::open({root, id, "call", "full"});
    check(writer.failure.ok() && writer.value);
    auto conflict = OpenWriter::open({root, id, "other", "full"});
    check(!conflict.failure.ok() && conflict.failure.system_error == EEXIST);
    auto chunk = std::string("abc", 3);
    writer = OpenWriter::append(std::move(writer.value), chunk);
    check(writer.failure.ok());
    writer = OpenWriter::append(std::move(writer.value), std::string("\0\xff", 2));
    check(writer.failure.ok());
    auto result = OpenWriter::finish(std::move(writer.value));
    check(result.failure.ok() && result.value.size == 5);
    check(result.value.digest ==
          "77cb6bea091ff250af304a09024b0c526be6a21014a91ab56e788c63a69e811f");
    check(read(result.value.path) == std::string("abc\0\xff", 5));
    struct stat details{};
    check(::stat(result.value.path.c_str(), &details) == 0 && (details.st_mode & 0777) == 0400);
    check(!std::filesystem::exists(root + "/" + id + ".pending"));
    auto replacement = OpenWriter::open({root, id, "other", "full"});
    check(replacement.failure.ok());
    auto denied = OpenWriter::finish(std::move(replacement.value));
    check(!denied.failure.ok() && denied.failure.system_error == EEXIST);
    check(read(result.value.path) == std::string("abc\0\xff", 5));
    check(!std::filesystem::exists(root + "/" + id + ".pending"));
    auto fresh = fresh_identity();
    check(fresh.failure.ok() && valid_identity(fresh.value));
    auto abandoned = OpenWriter::open({root, fresh.value, "abort", "full"});
    check(abandoned.failure.ok());
    check(OpenWriter::abort(std::move(abandoned.value)).ok());
    check(!std::filesystem::exists(root + "/" + fresh.value + ".pending"));
    check(remove_snapshot(root, result.value).ok());
    check(remove_snapshot(root, result.value).ok());
    check(!std::filesystem::exists(result.value.path));
    auto target = std::string(base) + "/unrelated";
    std::ofstream(target) << "keep";
    check(::symlink(target.c_str(), result.value.path.c_str()) == 0);
    check(remove_snapshot(root, result.value).code == FileCode::invalid);
    check(read(target) == "keep");
    std::error_code error;
    std::filesystem::remove_all(base, error);
    check(!error);
    std::cout << "native bounded writes, SHA-256, no-replace publication and cleanup verified\n";
}
