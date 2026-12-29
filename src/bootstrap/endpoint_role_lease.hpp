#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../persistence/io.hpp"
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <filesystem>

namespace pal::native_v1::bootstrap {
enum class RoleLeaseUse { absence, observation };
enum class RoleLeaseCode { inspection, lock, busy, present, replaced };
struct RoleLeaseFailure {
    RoleLeaseCode code;
    int system{};
    int cleanup{};
};
class RoleLifecycleLease {
    persistence::Descriptor data_, lock_;
    RoleLifecycleLease(persistence::Descriptor data, persistence::Descriptor lock)
        : data_(transfer::move(data)), lock_(transfer::move(lock)) {}

  public:
    RoleLifecycleLease(RoleLifecycleLease const&) = delete;
    RoleLifecycleLease& operator=(RoleLifecycleLease const&) = delete;
    RoleLifecycleLease(RoleLifecycleLease&&) noexcept = default;
    [[nodiscard]] int close() noexcept {
        auto lock = lock_.close(), data = data_.close();
        return lock ? lock : data;
    }
    [[nodiscard]] static std::variant<RoleLifecycleLease, RoleLeaseFailure>
    acquire(std::filesystem::path root_path, RoleLeaseUse use) {
        struct Acquisition {
            persistence::Descriptor root, data, lock;
            RoleLeaseFailure fail(RoleLeaseCode code, int system) noexcept {
                auto a = lock.close(), b = data.close(), c = root.close();
                return {code, system, a ? a : b ? b : c};
            }
        };
        Acquisition files{persistence::Descriptor(::pal::native_v1::posix::open_file(
                              root_path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)),
                          {},
                          {}};
        if (!files.root.valid())
            return files.fail(RoleLeaseCode::inspection, errno);
        files.data.reset(persistence::Descriptor(::pal::native_v1::posix::open_at(
            files.root.get(), "data", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        if (!files.data.valid() && errno == ENOENT) {
            if (::mkdirat(files.root.get(), "data", 0700) != 0 && errno != EEXIST)
                return files.fail(RoleLeaseCode::inspection, errno);
            files.data.reset(persistence::Descriptor(::pal::native_v1::posix::open_at(
                files.root.get(), "data", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)));
        }
        if (!files.data.valid())
            return files.fail(RoleLeaseCode::inspection, errno);
        // The existing Manager/cutover lifecycle fence; holding it neither
        // starts nor stops a process and grants no execution authority.
        files.lock.reset(persistence::Descriptor(::pal::native_v1::posix::open_at(
            files.data.get(), ".bunshin-lifecycle.lock",
            O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600)));
        if (!files.lock.valid())
            return files.fail(RoleLeaseCode::lock, errno);
        struct stat lock_info{}, data_info{}, path_lock{}, path_data{}, role{};
        if (::fstat(files.lock.get(), &lock_info) || ::fstat(files.data.get(), &data_info))
            return files.fail(RoleLeaseCode::inspection, errno);
        if (!S_ISREG(lock_info.st_mode))
            return files.fail(RoleLeaseCode::lock, EINVAL);
        int code;
        do {
            code = ::flock(files.lock.get(), LOCK_EX | LOCK_NB);
        } while (code && errno == EINTR);
        if (code)
            return files.fail(errno == EWOULDBLOCK || errno == EAGAIN ? RoleLeaseCode::busy
                                                                      : RoleLeaseCode::lock,
                              errno);
        if (::fstatat(files.root.get(), "data", &path_data, AT_SYMLINK_NOFOLLOW) ||
            ::fstatat(files.data.get(), ".bunshin-lifecycle.lock", &path_lock, AT_SYMLINK_NOFOLLOW))
            return files.fail(RoleLeaseCode::inspection, errno);
        if (data_info.st_dev != path_data.st_dev || data_info.st_ino != path_data.st_ino ||
            lock_info.st_dev != path_lock.st_dev || lock_info.st_ino != path_lock.st_ino)
            return files.fail(RoleLeaseCode::replaced, 0);
        do {
            code = ::fstatat(files.data.get(), ".bunshin-archive-cutover.json", &role,
                             AT_SYMLINK_NOFOLLOW);
        } while (code && errno == EINTR);
        if (!code)
            return files.fail(RoleLeaseCode::present, 0);
        if (errno != ENOENT)
            return files.fail(RoleLeaseCode::inspection, errno);
        do {
            code = ::fstatat(files.data.get(), "bunshin", &role, AT_SYMLINK_NOFOLLOW);
        } while (code && errno == EINTR);
        if (!code) {
            if (use == RoleLeaseUse::absence || !S_ISDIR(role.st_mode))
                return files.fail(RoleLeaseCode::present, 0);
        } else if (errno != ENOENT)
            return files.fail(RoleLeaseCode::inspection, errno);
        if (auto cleanup = files.root.close())
            return files.fail(RoleLeaseCode::inspection, cleanup);
        return RoleLifecycleLease(files.data.take(), files.lock.take());
    }
};
}
