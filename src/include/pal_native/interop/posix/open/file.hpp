#pragma once
#include <cerrno>
#include <fcntl.h>
#include <sys/types.h>
namespace pal::native_v1::posix {
// open(2) and openat(2) take a variadic mode. Keep the exact flags, path,
// descriptor, mode and errno at the ABI boundary. Never infer a creation mode.
inline bool set_nonblocking(int fd) noexcept {
    return ::fcntl(fd, F_SETFL, O_NONBLOCK) == 0;
}
inline bool close_on_exec(int fd) noexcept {
    return ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}
inline bool needs_mode(int flags) noexcept {
#ifdef O_TMPFILE
    if ((flags & O_TMPFILE) == O_TMPFILE)
        return true;
#endif
    return (flags & O_CREAT) != 0;
}
inline int open_file(char const* path, int flags) noexcept {
    if (needs_mode(flags)) {
        errno = EINVAL;
        return -1;
    }
    return ::open(path, flags);
}
inline int open_file(char const* path, int flags, mode_t mode) noexcept {
    return ::open(path, flags, mode);
}
inline int open_at(int dir, char const* path, int flags) noexcept {
    if (needs_mode(flags)) {
        errno = EINVAL;
        return -1;
    }
    return ::openat(dir, path, flags);
}
inline int open_at(int dir, char const* path, int flags, mode_t mode) noexcept {
    return ::openat(dir, path, flags, mode);
}
}
