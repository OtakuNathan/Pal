#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace pal::native_v1::demo {

// Literal launch description: an executable path plus its argv tail. Nothing is
// resolved through a shell and no environment is inherited from Pal settings.
struct LaunchSpec {
    std::filesystem::path executable;
    std::vector<std::string> arguments;
    std::filesystem::path stdout_path; // empty: inherited stdout is not redirected
    std::filesystem::path stderr_path;
};

struct ExitStatus {
    bool exited{true}; // false: terminated by a signal
    int code{0};       // exit code when exited, otherwise 0
    int signal{0};     // terminating signal when !exited, otherwise 0
};

// One supervised child writer in its own process group. The child is reaped here so
// no incarnation can overlap a successor. Linux additionally requests a parent-
// death signal; abrupt supervisor death on other POSIX hosts is not covered.
class ChildProcess {
  public:
    static std::optional<ChildProcess> spawn(LaunchSpec const&, std::string& diagnostic);

    ChildProcess(ChildProcess&& other) noexcept;
    ChildProcess& operator=(ChildProcess&& other) noexcept;
    ChildProcess(ChildProcess const&) = delete;
    ChildProcess& operator=(ChildProcess const&) = delete;
    ~ChildProcess();

    pid_t pid() const noexcept {
        return pid_;
    }
    bool reaped() const noexcept {
        return reaped_;
    }
    // Non-blocking observation; nullopt while the child is still running.
    std::optional<ExitStatus> poll();
    // Bounded wait; nullopt when the timeout expires first.
    std::optional<ExitStatus> wait(std::chrono::milliseconds timeout);
    // Cooperative stop (SIGTERM to the group, then SIGKILL after `grace`), always
    // followed by a reap. A clean exit code here means the writer finished on its
    // own instead of being stopped at a durable point.
    ExitStatus terminate(std::chrono::milliseconds grace);
    // Force process death without invoking a writer's cooperative shutdown.
    // An empty result does not prove that the child was reaped.
    std::optional<ExitStatus> crash_and_wait();

  private:
    explicit ChildProcess(pid_t pid) : pid_{pid} {}
    void install(ExitStatus status);

    pid_t pid_{0};
    bool reaped_{false};
    ExitStatus status_{};
};

// Poll until the file exists with exactly these bytes (writers publish markers by
// atomic rename). False plus the last observed state on timeout.
bool wait_for_file(std::filesystem::path const& path, std::string_view expected,
                   std::chrono::milliseconds timeout, std::string& diagnostic);

} // namespace pal::native_v1::demo
