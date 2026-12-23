#include "snapshot_file_io.hpp"
#include "snapshot_handoff.hpp"
#include "../../../src/persistence/snapshot_retirement_io.hpp"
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
void handoff(std::string runtime) {
    auto local = runtime + "/sidecars/browser/data/result-snapshots";
    auto host = runtime + "/data/result-snapshots";
    auto capture = [&](char suffix) {
        auto opened = OpenWriter::open({local, std::string(32, suffix), "tool-1", "page"});
        check(opened.failure.ok());
        auto appended = OpenWriter::append(std::move(opened.value), std::string(131099, suffix));
        check(appended.failure.ok());
        auto saved = OpenWriter::finish(std::move(appended.value));
        check(saved.failure.ok());
        return std::move(saved.value);
    };
    auto a = capture('b'), b = capture('c'), mismatch = b;
    mismatch.digest = std::string(64, 'f');
    auto output = host + "/" + a.id + ".txt";
    auto target = host + "/" + b.id + ".txt";
    check(!adopt_files({runtime, "browser", {a, mismatch}}).failure.ok());
    check(!std::filesystem::exists(output) && !std::filesystem::exists(target));
    check(!adopt_files({runtime, "../browser", {a}}).failure.ok());
    std::ofstream(target) << "unowned";
    check(!adopt_files({runtime, "browser", {a, b}}).failure.ok());
    check(!std::filesystem::exists(output) && read(target) == "unowned");
    check(::unlink(target.c_str()) == 0);
    auto adopted = adopt_files({runtime, "browser", {a, b}});
    check(adopted.failure.ok() && read(output) == read(a.path) && read(target) == read(b.path));
    check(::unlink(a.path.c_str()) == 0 && ::symlink(b.path.c_str(), a.path.c_str()) == 0);
    check(read(output) == std::string(131099, 'b'));
    check(::unlink(target.c_str()) == 0);
    std::ofstream(target) << std::string(131099, 'd');
    check(!retract_files(std::move(adopted.value)).ok());
    check(!std::filesystem::exists(output) && read(target) == std::string(131099, 'd'));
    a.digest = b.digest;
    check(!adopt_files({runtime, "browser", {a}}).failure.ok());
    check(::unlink(a.path.c_str()) == 0 && ::link(b.path.c_str(), a.path.c_str()) == 0);
    check(!adopt_files({runtime, "browser", {a}}).failure.ok());
    check(::unlink(a.path.c_str()) == 0);
    check(::symlink((runtime + "/sidecars/browser").c_str(),
                    (runtime + "/sidecars/alias").c_str()) == 0);
    check(::unlink(target.c_str()) == 0);
    check(!adopt_files({runtime, "alias", {b}}).failure.ok());
    check(!std::filesystem::exists(target));
}
int main() {
    std::array<char, 32> scratch{};
    std::snprintf(scratch.data(), scratch.size(), "/tmp/pal-snapshot-XXXXXX");
    auto base = ::mkdtemp(scratch.data());
    check(base != nullptr);
    std::error_code canonical_error;
    auto runtime_root = std::filesystem::canonical(base, canonical_error).string();
    check(!canonical_error);
    handoff(runtime_root);
    auto root = runtime_root + "/data/result-snapshots";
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
    // The durable-debt consumer's private effect validates the exact
    // physical identity, not only the snapshot filename.
    namespace retired = pal::native_v1::persistence::snapshot_retirement;
    check(!retired::retire(runtime_root, result.value).failure.ok());
    check(read(target) == "keep");
    check(::unlink(result.value.path.c_str()) == 0);
    std::ofstream(result.value.path, std::ios::binary) << "wrong";
    auto wrong = retired::retire(runtime_root, result.value);
    check(!wrong.failure.ok() && !wrong.removed && read(result.value.path) == "wrong");
    check(::unlink(result.value.path.c_str()) == 0);
    check(::mkdir(result.value.path.c_str(), 0700) == 0);
    check(!retired::retire(runtime_root, result.value).failure.ok());
    check(::rmdir(result.value.path.c_str()) == 0);
    auto captured = OpenWriter::open({root, id, "call", "full"});
    check(captured.failure.ok());
    captured = OpenWriter::append(std::move(captured.value), std::string("abc\0\xff", 5));
    check(captured.failure.ok());
    auto exact = OpenWriter::finish(std::move(captured.value));
    check(exact.failure.ok());
    auto foreign = exact.value;
    foreign.path = target;
    check(!retired::retire(runtime_root, std::move(foreign)).failure.ok());
    auto linked_root = runtime_root + "/linked";
    check(::symlink(runtime_root.c_str(), linked_root.c_str()) == 0);
    auto linked = exact.value;
    linked.path = linked_root + "/data/result-snapshots/" + id + ".txt";
    check(!retired::retire(linked_root, std::move(linked)).failure.ok());
    check(read(exact.value.path) == std::string("abc\0\xff", 5));
    auto unbound = root + "/" + std::string(32, 'b') + ".txt";
    std::ofstream(unbound) << "unbound";
    auto removed = retired::retire(runtime_root, exact.value);
    check(removed.failure.ok() && removed.removed && !std::filesystem::exists(exact.value.path));
    auto replay = retired::retire(runtime_root, exact.value);
    check(replay.failure.ok() && !replay.removed);
    check(read(unbound) == "unbound" && read(target) == "keep");
    // Missing managed directory is an idempotent absence only if its
    // actual parent exists and can be synchronized. An intermediate
    // symlink or a missing runtime root is not accepted as absence.
    auto isolated = runtime_root + "/isolated";
    check(::mkdir(isolated.c_str(), 0700) == 0);
    auto absent = exact.value;
    absent.path = isolated + "/data/result-snapshots/" + id + ".txt";
    check(retired::retire(isolated, absent).failure.ok());
    check(::symlink((runtime_root + "/data").c_str(), (isolated + "/data").c_str()) == 0);
    check(!retired::retire(isolated, absent).failure.ok());
    auto missing = isolated + "/missing";
    absent.path = missing + "/data/result-snapshots/" + id + ".txt";
    check(!retired::retire(missing, absent).failure.ok());

    std::error_code error;
    std::filesystem::remove_all(base, error);
    check(!error);
    std::cout << "native bounded writes, SHA-256, no-replace publication and cleanup verified\n";
}
