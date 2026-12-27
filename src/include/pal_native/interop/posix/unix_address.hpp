#pragma once
#include <sys/socket.h>
#include <sys/un.h>
#ifdef PAL_LIMITED_CPP
#include <limited_cpp/unsafe.hpp>
#endif
namespace pal::native_v1::interop {
// POSIX requires the generic socket type at the syscall boundary. Keep
// address family, object lifetime and size paired for the entire call.
inline int connect_unix(int fd, sockaddr_un const* address) noexcept {
#ifdef PAL_LIMITED_CPP
    return ::connect(fd, lcpp::unsafe_reinterpret_cast<sockaddr const*>(address), sizeof(*address));
#else
    return ::connect(fd, reinterpret_cast<sockaddr const*>(address), sizeof(*address));
#endif
}
inline int bind_unix(int fd, sockaddr_un const* address) noexcept {
#ifdef PAL_LIMITED_CPP
    return ::bind(fd, lcpp::unsafe_reinterpret_cast<sockaddr const*>(address), sizeof(*address));
#else
    return ::bind(fd, reinterpret_cast<sockaddr const*>(address), sizeof(*address));
#endif
}
}
