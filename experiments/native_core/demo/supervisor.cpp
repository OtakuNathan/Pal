#include "supervisor.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <new>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <signal.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

namespace pal::native_v1::demo {
namespace {

constexpr auto kPollInterval = std::chrono::milliseconds{2};
constexpr auto kReapTimeout = std::chrono::milliseconds{5000};

// Between fork and exec the child may only use async-signal-safe calls: every path
// and argument is already materialised by the parent.
bool redirect(char const* path, int target) noexcept {
    if (!*path)
        return true;
    int const descriptor = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (descriptor < 0)
        return false;
    if (descriptor == target)
        return true;
    bool const installed = ::dup2(descriptor, target) >= 0;
    return ::close(descriptor) == 0 && installed;
}

ExitStatus decode(int status) {
    if (WIFEXITED(status)) {
        return ExitStatus{true, WEXITSTATUS(status), 0};
    }
    if (WIFSIGNALED(status)) {
        return ExitStatus{false, 0, WTERMSIG(status)};
    }
    return ExitStatus{true, -1, 0};
}

std::string read_file(std::filesystem::path const& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return {};
    }
    return std::string{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
}

} // namespace

std::optional<ChildProcess> ChildProcess::spawn(LaunchSpec spec, std::string& diagnostic) {
    if (spec.executable.empty()) {
        diagnostic = "launch description has no executable";
        return std::nullopt;
    }
    // Point directly into the launch value. Keep the common argv on the stack:
    // a failed exec must call _exit without running allocator code in the child.
    std::string executable = spec.executable.native();
    auto const contains_nul = [](std::string_view value) {
        return value.find('\0') != std::string_view::npos;
    };
    if (contains_nul(executable) || contains_nul(spec.stdout_path.native()) ||
        contains_nul(spec.stderr_path.native()) ||
        std::any_of(spec.arguments.begin(), spec.arguments.end(), contains_nul)) {
        diagnostic = "embedded NUL in launch description";
        return std::nullopt;
    }
    auto const stdout_path = spec.stdout_path.c_str();
    auto const stderr_path = spec.stderr_path.c_str();
    auto const count = spec.arguments.size() + 2;
    std::array<char*, 32> local{};
    std::unique_ptr<char*[]> extended;
    if (count > local.size()) {
        extended.reset(new (std::nothrow) char*[count]);
        if (!extended) {
            diagnostic = "cannot allocate child argument table";
            return std::nullopt;
        }
    }
    auto argv = extended ? extended.get() : local.data();
    argv[0] = executable.data();
    for (std::size_t index = 0; index < spec.arguments.size(); ++index)
        argv[index + 1] = spec.arguments[index].data();
    argv[count - 1] = nullptr;

    pid_t const pid = ::fork();
    if (pid < 0) {
        diagnostic = std::string{"fork failed: "} + std::strerror(errno);
        return std::nullopt;
    }
    if (pid == 0) {
        ::setpgid(0, 0);
#if defined(__linux__)
        // Linux-only safeguard for an abrupt supervisor death; normal group
        // stop/reap remains identical on other POSIX hosts.
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        if (!redirect(stdout_path, STDOUT_FILENO) || !redirect(stderr_path, STDERR_FILENO))
            ::_exit(126);
        ::execv(argv[0], argv);
        ::_exit(127);
    }
    // Also set from the parent so group termination cannot race the child's exec.
    ::setpgid(pid, pid);
    diagnostic.clear();
    return ChildProcess{pid};
}

ChildProcess::ChildProcess(ChildProcess&& other) noexcept
    : pid_{std::exchange(other.pid_, 0)}, reaped_{other.reaped_}, status_{other.status_} {}

ChildProcess& ChildProcess::operator=(ChildProcess&& other) noexcept {
    if (this != &other) {
        if (pid_ > 0 && !reaped_) {
            terminate(kReapTimeout);
        }
        pid_ = std::exchange(other.pid_, 0);
        reaped_ = other.reaped_;
        status_ = other.status_;
    }
    return *this;
}

ChildProcess::~ChildProcess() {
    if (pid_ > 0 && !reaped_) {
        ::kill(-pid_, SIGKILL);
        wait(kReapTimeout);
    }
}

void ChildProcess::install(ExitStatus status) {
    reaped_ = true;
    status_ = status;
    pid_ = 0;
}

std::optional<ExitStatus> ChildProcess::poll() {
    if (reaped_) {
        return status_;
    }
    int status = 0;
    pid_t const result = ::waitpid(pid_, &status, WNOHANG);
    if (result == 0) {
        return std::nullopt;
    }
    if (result < 0) {
        if (errno == EINTR) {
            return std::nullopt;
        }
        // The child cannot be observed any more; report an unobservable exit rather
        // than pretending it succeeded.
        install(ExitStatus{true, -1, 0});
        return status_;
    }
    install(decode(status));
    return status_;
}

std::optional<ExitStatus> ChildProcess::wait(std::chrono::milliseconds timeout) {
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    while (true) {
        if (auto status = poll()) {
            return status;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return std::nullopt;
        }
        std::this_thread::sleep_for(kPollInterval);
    }
}

ExitStatus ChildProcess::terminate(std::chrono::milliseconds grace) {
    if (reaped_) {
        return status_;
    }
    if (::kill(-pid_, SIGTERM) != 0) {
        ::kill(pid_, SIGTERM);
    }
    if (auto status = wait(grace)) {
        return *status;
    }
    return crash_and_wait().value_or(ExitStatus{true, -1, 0});
}

std::optional<ExitStatus> ChildProcess::crash_and_wait() {
    if (auto status = poll())
        return status;
    if (::kill(-pid_, SIGKILL) != 0) {
        ::kill(pid_, SIGKILL);
    }
    return wait(kReapTimeout);
}

bool wait_for_file(std::filesystem::path const& path, std::string_view expected,
                   std::chrono::milliseconds timeout, std::string& diagnostic) {
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    std::string observed;
    while (true) {
        observed = read_file(path);
        if (observed == expected) {
            diagnostic.clear();
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            diagnostic = "marker " + path.string() + " did not reach the expected content";
            if (observed.empty()) {
                diagnostic += " (absent or empty)";
            } else {
                diagnostic += " (observed '" + observed + "')";
            }
            return false;
        }
        std::this_thread::sleep_for(kPollInterval);
    }
}

} // namespace pal::native_v1::demo
