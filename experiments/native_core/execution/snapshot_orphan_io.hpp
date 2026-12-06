#pragma once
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
            std::fprintf(stderr, "native snapshot directory cleanup failed (%d)\n", errno);
    }
};
inline SweepEffect sweep_orphans(std::string root, Ids retained) {
    SweepEffect result{};
    int descriptor = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (descriptor < 0) {
        if (errno != ENOENT)
            result.failure = system_failure(FileStage::directory);
        return result;
    }
    std::unique_ptr<DIR, DirectoryStreamDeleter> stream(::fdopendir(descriptor));
    if (!stream) {
        result.failure = system_failure(FileStage::scan);
        if (::close(descriptor) != 0)
            result.failure.cleanup_error = errno;
        return result;
    }
    while (true) {
        errno = 0;
        auto* entry = ::readdir(stream.get());
        if (!entry) {
            if (errno)
                result.failure = system_failure(FileStage::scan);
            break;
        }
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
            ++result.removed;
        else if (errno != ENOENT)
            result.failures.push_back({std::string(name), system_failure(FileStage::unlink)});
    }
    if (::closedir(stream.release()) != 0) {
        auto error = errno;
        if (result.failure.ok())
            result.failure = system_failure(FileStage::close_directory, error);
        else
            result.failure.cleanup_error = error;
    }
    return result;
}
}
