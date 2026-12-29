#pragma once
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "file_text.hpp"
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#elif defined(__APPLE__)
#include <crt_externs.h>
#endif

namespace pal::native_v1::execution::local_process {
using Clock = std::chrono::steady_clock;
struct Input {
    std::vector<std::string> argv;
    std::string cwd, root;
    unsigned timeout = 0;
    std::optional<std::string> input;
};
struct Stream {
    file_buffer::Buffer data;
    std::string sha256;
    int error = 0;
};
struct Result {
    int error = 0;
    bool started = false;
    std::optional<int> status;
    bool expired = false, cancelled = false, signalled = false;
    Stream out, err;
};

// Non-interactive input and output never use pipes. Descriptors are private
// and unlinked before spawn. The read side uses pread so it cannot change
// the file offset of any descendants that inherited stdout/stderr.
class Descriptor {
    int fd_ = -1;

  public:
    Descriptor() = default;
    Descriptor(Descriptor const&) = delete;
    ~Descriptor() {
        if (fd_ >= 0)
            ::close(fd_);
    }
    int get() const noexcept {
        return fd_;
    }
#if defined(__linux__)
    int bind_directory(std::string_view path) noexcept {
        fd_ = ::pal::native_v1::posix::open_file(path.data(), O_PATH | O_CLOEXEC | O_DIRECTORY);
        return fd_ < 0 ? errno : 0;
    }
#endif
    int scratch(std::string root) noexcept {
        root += "/shell-XXXXXX";
#if defined(__linux__)
        fd_ = ::mkostemp(root.data(), O_CLOEXEC);
#else
        fd_ = ::mkstemp(root.data());
#endif
        if (fd_ < 0)
            return errno;
        if (::unlink(root.c_str()))
            return errno;
        if (fd_ <= 2)
            return EBADF;
        if (!posix::close_on_exec(fd_))
            return errno;
        return 0;
    }
    int fill(std::string_view data) const noexcept {
        while (!data.empty()) {
            auto n = ::write(fd_, data.data(), data.size());
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return n < 0 ? errno : EIO;
            data.remove_prefix(static_cast<std::size_t>(n));
        }
        return ::lseek(fd_, 0, SEEK_SET) < 0 ? errno : 0;
    }
    Stream capture() const noexcept {
        struct stat st{};
        if (::fstat(fd_, &st) < 0)
            return {{}, {}, errno};
        Stream stream;
        std::array<char, 65536> buffer;
        for (off_t offset = 0; offset < st.st_size;) {
            auto n = ::pread(
                fd_, buffer.data(),
                static_cast<std::size_t>(std::min<off_t>(buffer.size(), st.st_size - offset)),
                offset);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return {{}, {}, n < 0 ? errno : EIO};
            if (!stream.data.append(buffer.data(), static_cast<std::size_t>(n)))
                return {{}, {}, ENOMEM};
            offset += n;
        }
        auto hash = file_text::digest(file_buffer::view(&stream.data));
        stream.sha256.assign(hash.data(), hash.size());
        return stream;
    }
};
struct Spawn {
#if defined(__linux__)
    Descriptor directory;
#endif
    posix_spawn_file_actions_t files{};
    posix_spawnattr_t attr{};
    int file_error = posix_spawn_file_actions_init(&files);
    int attr_error = posix_spawnattr_init(&attr);
    Spawn() = default;
    Spawn(Spawn const&) = delete;
    ~Spawn() {
        if (!file_error)
            posix_spawn_file_actions_destroy(&files);
        if (!attr_error)
            posix_spawnattr_destroy(&attr);
    }
    int configure(std::string_view cwd, int in, int out, int err) noexcept {
        if (file_error || attr_error)
            return file_error ? file_error : attr_error;
        if (!cwd.empty()) {
#if defined(__linux__)
            if (auto e = directory.bind_directory(cwd))
                return e;
            if (auto e = posix_spawn_file_actions_addfchdir_np(&files, directory.get()))
                return e;
#else
            if (auto e = posix_spawn_file_actions_addchdir_np(&files, cwd.data()))
                return e;
#endif
        }
        auto rc = in < 0 ? posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0)
                         : posix_spawn_file_actions_adddup2(&files, in, 0);
        if (rc)
            return rc;
        if (auto e = posix_spawn_file_actions_adddup2(&files, out, 1))
            return e;
        if (auto e = posix_spawn_file_actions_adddup2(&files, err, 2))
            return e;
        short flags = POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#if defined(__APPLE__)
        flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
        if (auto e = posix_spawn_file_actions_addclosefrom_np(&files, 3))
            return e;
#endif
        sigset_t signals;
        sigemptyset(&signals);
        if (auto e = posix_spawnattr_setsigmask(&attr, &signals))
            return e;
        sigaddset(&signals, SIGPIPE);
        if (auto e = posix_spawnattr_setsigdefault(&attr, &signals))
            return e;
        return posix_spawnattr_setflags(&attr, flags);
    }
};

struct Work {
    Input input;
    std::vector<std::string> env;
    Descriptor out, err;
    int error = 0;
    pid_t pid = -1;
    std::optional<Clock::time_point> deadline;
    struct Capture {
        Stream out, err;
    };
    std::optional<Capture> collected;
    explicit Work(Input request) noexcept : input(transfer::move(request)) {
        // Snapshot at Portal admission before the interpreter can mutate environ.
#if defined(__APPLE__)
        auto entries = *_NSGetEnviron();
#else
        auto entries = ::environ;
#endif
        if (entries)
            for (; *entries; ++entries)
                env.emplace_back(*entries);
    }
    Work(Work const&) = delete;
    ~Work() {
        if (pid <= 0)
            return;
        // Only an abandoned owner can reach teardown with a live child.
        int status{};
        pid_t rc;
        do
            rc = ::waitpid(pid, &status, WNOHANG);
        while (rc < 0 && errno == EINTR);
        if (rc == 0) {
            ::kill(-pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
        }
    }
    int launch() noexcept {
        if (auto e = file_commit::mkdirs(file_commit::native_path(input.root), 0700))
            return -e;
        Descriptor in;
        if (input.input) {
            if (auto e = in.scratch(input.root))
                return e;
            if (auto e = in.fill(*input.input))
                return e;
        }
        if (auto e = out.scratch(input.root))
            return e;
        if (auto e = err.scratch(input.root))
            return e;
        Spawn settings;
        if (auto e = settings.configure(input.cwd, in.get(), out.get(), err.get()))
            return e;
        // POSIX borrows both terminated vectors only during spawn.
        auto pointers = [](std::span<std::string> strings, std::vector<char*>* view) {
            view->reserve(strings.size() + 1);
            for (auto it = strings.begin(); it != strings.end(); ++it)
                view->push_back(it->data());
            view->push_back(nullptr);
        };
        std::vector<char*> argv, environment;
        pointers(input.argv, &argv);
        pointers(env, &environment);
        pid_t child = -1;
        int rc = ::posix_spawnp(&child, argv.front(), &settings.files, &settings.attr, argv.data(),
                                environment.data());
        env.clear();
        if (rc)
            return rc;
        pid = child;
        deadline.emplace(Clock::now() + std::chrono::milliseconds(input.timeout));
        return 0;
    }
    void collect() noexcept {
        collected.emplace(Capture{out.capture(), err.capture()});
    }
};
}
