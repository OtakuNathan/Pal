#pragma once
#include <uv.h>
#include <sys/wait.h>
namespace pal::native_v1::interop {
// Couple the libuv tag to its only valid payload. The caller retains the fd.
inline void inherit_descriptor(uv_stdio_container_t* slot, int fd) noexcept {
    slot->flags = UV_INHERIT_FD;
    slot->data.fd = fd;
}
// No reaping. A positive pid identifies an exited child, zero a pending
// child. On error preserve errno for the manager's existing policy.
[[nodiscard]] inline pid_t observe_exit(pid_t pid) noexcept {
    siginfo_t info{};
    if (::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) < 0)
        return -1;
    return info.si_pid;
}
}
