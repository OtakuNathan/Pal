#pragma once
#include "file.hpp"
namespace pal::native_v1::posix {
inline int file_flags(int fd) noexcept {
    return ::fcntl(fd, F_GETFL);
}
inline bool set_flags(int fd, int flags) noexcept {
    return ::fcntl(fd, F_SETFL, flags) == 0;
}
inline int duplicate_cloexec(int fd, int minimum) noexcept {
    return ::fcntl(fd, F_DUPFD_CLOEXEC, minimum);
}
}
