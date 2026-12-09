#pragma once
#include "../persistence/io.hpp"
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <filesystem>

namespace pal::native_v1::bootstrap {
enum class RoleAbsenceCode { inspection, lock, busy, present, replaced };
struct RoleAbsenceFailure {
  RoleAbsenceCode code;
  int system{};
  int cleanup{};
};
class RoleAbsenceLease {
  persistence::Descriptor data_, lock_;
  RoleAbsenceLease(persistence::Descriptor data, persistence::Descriptor lock) : data_(std::move(data)), lock_(std::move(lock)) {}

public:
  RoleAbsenceLease(RoleAbsenceLease const&) = delete;
  RoleAbsenceLease& operator=(RoleAbsenceLease const&) = delete;
  RoleAbsenceLease(RoleAbsenceLease&&) noexcept = default;
  [[nodiscard]] int close() noexcept {
    auto lock = lock_.close(), data = data_.close();
    return lock ? lock : data;
  }
  [[nodiscard]] static std::variant<RoleAbsenceLease, RoleAbsenceFailure> acquire(std::filesystem::path root_path) {
    persistence::Descriptor root(::open(root_path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)), data, lock;
    auto fail = [&](RoleAbsenceCode code, int system) -> std::variant<RoleAbsenceLease, RoleAbsenceFailure> {
      auto a = lock.close(), b = data.close(), c = root.close();
      return RoleAbsenceFailure{code, system, a ? a : b ? b : c};
    };
    if(!root.valid()) return fail(RoleAbsenceCode::inspection, errno);
    data = persistence::Descriptor(::openat(root.get(), "data", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if(!data.valid() && errno == ENOENT) {
      if(::mkdirat(root.get(), "data", 0700) != 0 && errno != EEXIST) return fail(RoleAbsenceCode::inspection, errno);
      data = persistence::Descriptor(::openat(root.get(), "data", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    }
    if(!data.valid()) return fail(RoleAbsenceCode::inspection, errno);
    // The existing Manager/cutover lifecycle fence; no process is started,
    // stopped, inspected, or permitted to operate by this observation.
    lock = persistence::Descriptor(::openat(data.get(), ".bunshin-lifecycle.lock", O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
    if(!lock.valid()) return fail(RoleAbsenceCode::lock, errno);
    struct stat lock_info{}, data_info{}, path_lock{}, path_data{}, role{};
    if(::fstat(lock.get(), &lock_info) || ::fstat(data.get(), &data_info)) return fail(RoleAbsenceCode::inspection, errno);
    if(!S_ISREG(lock_info.st_mode)) return fail(RoleAbsenceCode::lock, EINVAL);
    int code;
    do { code = ::flock(lock.get(), LOCK_EX | LOCK_NB); } while(code && errno == EINTR);
    if(code) return fail(errno == EWOULDBLOCK || errno == EAGAIN ? RoleAbsenceCode::busy : RoleAbsenceCode::lock, errno);
    if(::fstatat(root.get(), "data", &path_data, AT_SYMLINK_NOFOLLOW) || ::fstatat(data.get(), ".bunshin-lifecycle.lock", &path_lock, AT_SYMLINK_NOFOLLOW))
      return fail(RoleAbsenceCode::inspection, errno);
    if(data_info.st_dev != path_data.st_dev || data_info.st_ino != path_data.st_ino || lock_info.st_dev != path_lock.st_dev ||
       lock_info.st_ino != path_lock.st_ino)
      return fail(RoleAbsenceCode::replaced, 0);
    do { code = ::fstatat(data.get(), "bunshin", &role, AT_SYMLINK_NOFOLLOW); } while(code && errno == EINTR);
    if(!code) return fail(RoleAbsenceCode::present, 0);
    if(errno != ENOENT) return fail(RoleAbsenceCode::inspection, errno);
    if(auto cleanup = root.close()) return fail(RoleAbsenceCode::inspection, cleanup);
    return RoleAbsenceLease(std::move(data), std::move(lock));
  }
};
}
