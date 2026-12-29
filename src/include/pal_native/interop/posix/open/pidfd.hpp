#pragma once
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#if __has_include(<sys/pidfd.h>)
// glibc releases including 2.41 declare these without C++ linkage guards.
extern "C" {
#include <sys/pidfd.h>
}
#endif
#endif
namespace pal::native_v1::posix {
#if defined(__linux__) && defined(SYS_pidfd_open)
inline int pid_descriptor(pid_t child) noexcept {
#if __has_include(<sys/pidfd.h>)
    return ::pidfd_open(child, 0);
#else
    return static_cast<int>(::syscall(SYS_pidfd_open, child, 0u));
#endif
}
#endif
}
