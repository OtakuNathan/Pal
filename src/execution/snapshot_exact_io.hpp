#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "snapshot_file_io.hpp"
#include <optional>

namespace pal::native_v1::execution::snapshots::exact_io {
namespace files = execution::snapshots::files;
using execution::snapshots::Ref;

// Only the current owner can retire a reference. Both the pending sidecar
// receipt and the durable checkpoint debt require the same identity proof.
struct Receipt {
    files::Failure failure{};
    bool removed{};
};

inline files::Outcome<files::Descriptor> open_directory(std::string path) {
    if (path.empty() || path.front() != '/' || path.back() == '/' ||
        path.find('\0') != std::string::npos)
        return {{files::FileCode::invalid, files::FileStage::directory}};
    std::optional<files::Descriptor> current(
        std::in_place, ::pal::native_v1::posix::open_file("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (current->get() < 0)
        return {files::system_failure(files::FileStage::directory)};
    std::size_t begin = 1;
    while (begin < path.size()) {
        auto end = path.find('/', begin);
        auto component = path.substr(begin, end == std::string::npos ? end : end - begin);
        if (component.empty() || component == "." || component == "..")
            return {{files::FileCode::invalid, files::FileStage::directory}};
        auto child = ::pal::native_v1::posix::open_at(
            current->get(), component.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (child < 0)
            return {files::system_failure(files::FileStage::directory)};
        // Transfer ownership without allowing an implicit descriptor copy.
        files::Descriptor next(child);
        if (auto error = current->close())
            return {files::system_failure(files::FileStage::close_directory, error)};
        current.emplace(transfer::move(next));
        if (end == std::string::npos)
            break;
        begin = end + 1;
    }
    return {{}, *transfer::move(current)};
}

inline Receipt retire(std::string runtime_root, Ref ref) {
    using files::FileCode;
    using files::FileStage;
    if (!files::valid_identity(ref.id) ||
        ref.path != runtime_root + "/data/result-snapshots/" + ref.id + ".txt" ||
        ref.digest.size() != 64 || !std::all_of(ref.digest.begin(), ref.digest.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }))
        return {{FileCode::invalid, FileStage::identity}};
    auto opened = open_directory(runtime_root);
    if (!opened.failure.ok())
        return {opened.failure};
    auto root = transfer::move(opened).value;
    auto sync = [](int fd, bool removed) -> Receipt {
        if (::fsync(fd) != 0)
            return {files::system_failure(FileStage::sync_directory), removed};
        return {{}, removed};
    };
    files::Descriptor data(::pal::native_v1::posix::open_at(
        root.get(), "data", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (data.get() < 0)
        return errno == ENOENT ? sync(root.get(), false)
                               : Receipt{files::system_failure(FileStage::directory)};
    files::Descriptor directory(::pal::native_v1::posix::open_at(
        data.get(), "result-snapshots", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (directory.get() < 0)
        return errno == ENOENT ? sync(data.get(), false)
                               : Receipt{files::system_failure(FileStage::directory)};
    auto name = ref.id + ".txt";
    struct stat initial{};
    if (::fstatat(directory.get(), name.c_str(), &initial, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT ? sync(directory.get(), false)
                               : Receipt{files::system_failure(FileStage::identity)};
    if (!S_ISREG(initial.st_mode) || initial.st_size < 0 ||
        static_cast<std::uint64_t>(initial.st_size) != ref.size)
        return {{FileCode::invalid, FileStage::identity}};
    files::Descriptor file(::pal::native_v1::posix::open_at(
        directory.get(), name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (file.get() < 0)
        return {files::system_failure(FileStage::open)};
    struct stat actual{};
    if (::fstat(file.get(), &actual) != 0)
        return {files::system_failure(FileStage::identity)};
    auto same = [](struct stat a, struct stat b) {
        return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
               S_ISREG(b.st_mode);
    };
    if (!same(initial, actual))
        return {{FileCode::invalid, FileStage::identity}};
    files::Digest digest(EVP_MD_CTX_new());
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1)
        return {files::crypto_failure()};
    std::array<unsigned char, 16384> buffer{};
    auto remaining = ref.size;
    while (remaining) {
        auto count =
            ::read(file.get(), buffer.data(), std::min<std::uint64_t>(remaining, buffer.size()));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            return {files::system_failure(FileStage::source_read)};
        if (count == 0)
            return {{FileCode::invalid, FileStage::identity}};
        if (EVP_DigestUpdate(digest.get(), buffer.data(), static_cast<std::size_t>(count)) != 1)
            return {files::crypto_failure()};
        remaining -= static_cast<std::uint64_t>(count);
    }
    std::array<unsigned char, 32> hash{};
    unsigned int size{};
    if (EVP_DigestFinal_ex(digest.get(), hash.data(), &size) != 1 || size != hash.size())
        return {files::crypto_failure()};
    if (files::hex(hash) != ref.digest)
        return {{FileCode::invalid, FileStage::digest}};
    struct stat observed{};
    if (::fstatat(directory.get(), name.c_str(), &observed, AT_SYMLINK_NOFOLLOW) != 0)
        return {files::system_failure(FileStage::identity)};
    if (!same(actual, observed))
        return {{FileCode::invalid, FileStage::identity}};
    if (::unlinkat(directory.get(), name.c_str(), 0) != 0)
        return {files::system_failure(FileStage::unlink)};
    auto receipt = sync(directory.get(), true);
    if (auto error = file.close()) {
        if (receipt.failure.ok())
            return {files::system_failure(FileStage::close_file, error), receipt.removed};
        else
            receipt.failure.cleanup_error = error;
    }
    return receipt;
}
}
