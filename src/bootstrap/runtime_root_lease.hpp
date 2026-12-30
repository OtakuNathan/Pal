#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../persistence/io.hpp"
#include "endpoint_migration_fence.hpp"
#include <variant>

namespace pal::native_v1::bootstrap {
enum class RuntimeLeaseCode {
    root_open,
    native_busy,
    package_directory,
    lock_open,
    lock_type,
    legacy_busy,
    io,
    replaced
};
struct RuntimeLeaseCleanup {
    int package = 0, root = 0;
    [[nodiscard]] bool ok() const noexcept {
        return !package && !root;
    }
};
struct RuntimeLeaseFailure {
    RuntimeLeaseCode code;
    int system = 0, directory_cleanup = 0;
    RuntimeLeaseCleanup cleanup{};
};
// The root-directory lease excludes older independent Native hosts. The
// package file lease is the exact inode used by the portable host, config
// CLIs and offline package operations. Neither lock is a readiness flag.
// The file and directory are never unlinked during release.
class RuntimeRootLease {
    persistence::Descriptor root_, package_;
    RuntimeRootLease(persistence::Descriptor root, persistence::Descriptor package)
        : root_(transfer::move(root)), package_(transfer::move(package)) {}
    static int exclusive(int fd) noexcept {
        int code;
        do {
            code = ::flock(fd, LOCK_EX | LOCK_NB);
        } while (code && errno == EINTR);
        return code ? errno : 0;
    }
    static bool busy(int error) noexcept {
        return error == EAGAIN || error == EWOULDBLOCK;
    }
    static bool same(struct stat a, struct stat b) noexcept {
        return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
    }

  public:
    RuntimeRootLease() = default;
    RuntimeRootLease(RuntimeRootLease const&) = delete;
    RuntimeRootLease& operator=(RuntimeRootLease const&) = delete;
    RuntimeRootLease(RuntimeRootLease&&) noexcept = default;
    RuntimeRootLease& operator=(RuntimeRootLease&&) = delete;
    [[nodiscard]] RuntimeLeaseCleanup close() noexcept {
        return {package_.close(), root_.close()};
    }
    [[nodiscard]] bool matches(std::string canonical_root) const noexcept {
        struct stat held{}, named{}, lock{}, current{};
        if (!root_.valid() || !package_.valid() || ::fstat(root_.get(), &held) ||
            ::lstat(canonical_root.c_str(), &named) || !S_ISDIR(named.st_mode) ||
            !same(held, named))
            return false;
        persistence::Descriptor folder(::pal::native_v1::posix::open_at(
            root_.get(), "packages", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        auto exact = folder.valid() && !::fstat(package_.get(), &lock) &&
                     !::fstatat(folder.get(), ".runtime.lock", &current, AT_SYMLINK_NOFOLLOW) &&
                     S_ISREG(current.st_mode) && same(lock, current);
        return !folder.close() && exact;
    }
    // A fresh scoped descriptor for cold storage preparation under this
    // exact root lease; no borrowed fd escapes the lease owner.
    [[nodiscard]] persistence::Descriptor directory() const noexcept {
        return persistence::Descriptor(::pal::native_v1::posix::open_at(
            root_.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    }
    // The offline endpoint migration owns this marker under the same package
    // lease. Observe it relative to the held directory, before any database,
    // journal or secret owner opens. Never read, follow, remove or repair it.
    [[nodiscard]] std::optional<EndpointMigrationFenceFailure>
    endpoint_migration_fence() const noexcept {
        if (!root_.valid() || !package_.valid())
            return EndpointMigrationFenceFailure{EndpointMigrationFenceCode::inspection_failed,
                                                 EBADF};
        return inspect_endpoint_migration_marker(root_.get());
    }
    [[nodiscard]] static std::variant<RuntimeRootLease, RuntimeLeaseFailure>
    acquire(std::string root_path) {
        struct Acquisition {
            persistence::Descriptor root, packages, file;
            RuntimeLeaseFailure fail(RuntimeLeaseCode code, int system) noexcept {
                auto directory_cleanup = packages.close();
                return {code, system, directory_cleanup, {file.close(), root.close()}};
            }
        } held;
        if (root_path.empty() || root_path.find('\0') != root_path.npos)
            return held.fail(RuntimeLeaseCode::root_open, EINVAL);
        held.root.reset(persistence::Descriptor(::pal::native_v1::posix::open_file(
            root_path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!held.root.valid())
            return held.fail(RuntimeLeaseCode::root_open, errno);
        if (auto error = exclusive(held.root.get()))
            return held.fail(busy(error) ? RuntimeLeaseCode::native_busy : RuntimeLeaseCode::io,
                             error);
        held.packages.reset(persistence::Descriptor(::pal::native_v1::posix::open_at(
            held.root.get(), "packages", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!held.packages.valid() && errno == ENOENT) {
            if (::mkdirat(held.root.get(), "packages", 0700) != 0 && errno != EEXIST)
                return held.fail(RuntimeLeaseCode::package_directory, errno);
            held.packages.reset(persistence::Descriptor(::pal::native_v1::posix::open_at(
                held.root.get(), "packages", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        }
        if (!held.packages.valid())
            return held.fail(RuntimeLeaseCode::package_directory, errno);
        // Python runtime_lease opens this path in append mode. O_NONBLOCK and
        // no-follow avoid waiting on an unexpected FIFO or following a symlink.
        held.file.reset(persistence::Descriptor(::pal::native_v1::posix::open_at(
            held.packages.get(), ".runtime.lock",
            O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600)));
        if (!held.file.valid())
            return held.fail(RuntimeLeaseCode::lock_open, errno);
        struct stat lock_info{}, dir_info{}, path_lock{}, path_dir{};
        if (::fstat(held.file.get(), &lock_info) || ::fstat(held.packages.get(), &dir_info))
            return held.fail(RuntimeLeaseCode::io, errno);
        if (!S_ISREG(lock_info.st_mode))
            return held.fail(RuntimeLeaseCode::lock_type, EINVAL);
        if (auto error = exclusive(held.file.get()))
            return held.fail(busy(error) ? RuntimeLeaseCode::legacy_busy : RuntimeLeaseCode::io,
                             error);
        // Confirm that the named entries still identify the admitted inodes.
        // The configured runtime directory must remain under operator ownership.
        if (::fstatat(held.root.get(), "packages", &path_dir, AT_SYMLINK_NOFOLLOW) ||
            ::fstatat(held.packages.get(), ".runtime.lock", &path_lock, AT_SYMLINK_NOFOLLOW))
            return held.fail(RuntimeLeaseCode::io, errno);
        if (!same(dir_info, path_dir) || !same(lock_info, path_lock))
            return held.fail(RuntimeLeaseCode::replaced, 0);
        if (auto error = held.packages.close())
            return held.fail(RuntimeLeaseCode::io, error);
        return RuntimeRootLease(held.root.take(), held.file.take());
    }
};
}
