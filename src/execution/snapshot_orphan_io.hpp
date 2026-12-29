#pragma once
#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "snapshot_file_io.hpp"
#include <dirent.h>

namespace pal::native_v1::execution::snapshots::files {
struct OrphanFailure {
    std::string name;
    Failure failure;
};
struct SweepEffect {
    Failure failure{};
    std::uint64_t removed = 0;
    std::vector<OrphanFailure> failures{};
};
struct DirectoryStreamDeleter {
    void operator()(DIR* value) const noexcept {
        if (::closedir(value) != 0)
            stdio::line(stderr,
                        {"native snapshot directory cleanup failed (", std::to_string(errno), ")"});
    }
};
inline SweepEffect sweep_orphans(std::string root, Ids retained) {
    std::vector<OrphanFailure> failures;
    std::uint64_t removed = 0;
    int descriptor = ::pal::native_v1::posix::open_file(root.c_str(), O_RDONLY | O_DIRECTORY |
                                                                          O_CLOEXEC | O_NOFOLLOW);
    if (descriptor < 0)
        return {errno == ENOENT ? Failure{} : system_failure(FileStage::directory)};
    std::unique_ptr<DIR, DirectoryStreamDeleter> stream(::fdopendir(descriptor));
    if (!stream) {
        auto failure = system_failure(FileStage::scan);
        if (::close(descriptor) != 0)
            failure.cleanup_error = errno;
        return {failure};
    }
    while (true) {
        errno = 0;
        auto* entry = ::readdir(stream.get());
        if (!entry)
            break;
        // Only managed identity names qualify. Never traverse a child
        // directory or follow a symlink while retiring an orphan entry.
        std::string_view name(entry->d_name);
        if (name.size() != 36 && name.size() != 40)
            continue;
        auto id = name.substr(0, 32);
        auto extension = name.substr(32);
        if (!valid_identity(id) || (extension != ".txt" && extension != ".pending") ||
            retained.contains(id))
            continue;
        if (::unlinkat(::dirfd(stream.get()), entry->d_name, 0) == 0)
            ++removed;
        else if (errno != ENOENT)
            failures.push_back({std::string(name), system_failure(FileStage::unlink)});
    }
    const auto scan_error = errno;
    const auto close_error = ::closedir(stream.release()) != 0 ? errno : 0;
    if (scan_error)
        return {{FileCode::system, FileStage::scan, scan_error, close_error},
                removed,
                transfer::move(failures)};
    return {close_error ? system_failure(FileStage::close_directory, close_error) : Failure{},
            removed, transfer::move(failures)};
}
}
