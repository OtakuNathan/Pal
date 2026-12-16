#pragma once
#include "owner_cell.hpp"
#include "file_cancellation.hpp"
#include "file_buffer.hpp"
#include <uv.h>
#include <array>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <algorithm>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#include <sys/locking.h>
#else
#include <sys/file.h>
#include <sys/stat.h>
#endif
#define SM_DEF "file_commit_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution::file_commit {
struct Phase final : jacquard::FileCommitPhase::Machine<Phase> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Phase::validate_rulebook());
struct Bytes {
    std::string value;
};
struct Request {
    Bytes path, lock_root;
    std::uint64_t bucket;
    std::optional<Bytes> expected;
    Bytes replacement;
    bool create_parents;
    // Native service transfers storage; Portal retains its owning byte-string ABI.
    file_buffer::Buffer observed, planned;
    bool native_payload = false;
};
enum class Stage : std::uint64_t {
    none,
    invalid,
    lock_directory,
    lock_open,
    lock_acquire,
    parent_create,
    parent_kind,
    temporary_open,
    temporary_write,
    temporary_sync,
    temporary_close,
    appeared,
    disappeared,
    unreadable,
    changed,
    source_mode,
    temporary_mode,
    replace,
    directory_open,
    directory_sync,
    directory_close,
    temporary_remove,
    lock_release,
    lock_close,
    allocation,
    submission,
    backend,
    cancelled
};
struct Result {
    Stage stage = Stage::none;
    int uv_error = 0, system_error = 0;
    bool applied = false, directory_synced = false;
    file_cancellation::Kind cancellation = file_cancellation::Kind::none;
    bool work_started = false;
};
inline void require(bool value) noexcept {
    if (!value)
        std::terminate();
}
inline std::string path_bytes(std::filesystem::path const& path) {
#ifdef _WIN32
    auto bytes = path.u8string();
    return {reinterpret_cast<char const*>(bytes.data()), bytes.size()};
#else
    return path.native();
#endif
}
inline std::filesystem::path native_path(std::string const& value) {
#ifdef _WIN32
    return std::filesystem::u8path(value);
#else
    return std::filesystem::path(value);
#endif
}
struct State {
    Request request;
    std::string parent, temporary_pattern, lock_path;
    Phase phase;
    Result result;
    explicit State(Request input) : request(std::move(input)) {
        auto path = native_path(request.path.value);
        parent = path_bytes(path.parent_path());
        temporary_pattern = path_bytes(
            path.parent_path() / native_path("." + path_bytes(path.filename()) + ".pal-XXXXXX"));
        auto digits = std::to_string(request.bucket);
        lock_path = path_bytes(
            native_path(request.lock_root.value) /
            native_path("bucket-" + std::string(digits.size() < 3 ? 3 - digits.size() : 0, '0') +
                        digits + ".lock"));
    }
};
template <class F> inline auto fs(F function) noexcept {
    uv_fs_t request{};
    const auto code = function(&request);
    uv_fs_req_cleanup(&request);
    return code;
}
inline int stat(std::string const& path, uv_stat_t& result) noexcept {
    uv_fs_t request{};
    const int code = uv_fs_stat(nullptr, &request, path.c_str(), nullptr);
    if (code == 0)
        result = request.statbuf;
    uv_fs_req_cleanup(&request);
    return code;
}
inline bool directory(uv_stat_t const& info) noexcept {
#ifdef _WIN32
    return (info.st_mode & _S_IFMT) == _S_IFDIR;
#else
    return S_ISDIR(info.st_mode);
#endif
}
inline bool regular(uv_stat_t const& info) noexcept {
#ifdef _WIN32
    return (info.st_mode & _S_IFMT) == _S_IFREG;
#else
    return S_ISREG(info.st_mode);
#endif
}
inline int mkdirs(std::filesystem::path const& path, int mode) {
    const auto name = path_bytes(path);
    uv_stat_t info{};
    const auto existing = stat(name, info);
    if (existing == 0)
        return directory(info) ? 0 : UV_EEXIST;
    if (existing != UV_ENOENT)
        return existing;
    auto parent = path.parent_path();
    if (parent != path && !parent.empty())
        if (auto code = mkdirs(parent, 0777))
            return code == UV_EEXIST ? UV_ENOTDIR : code;
    auto code = fs([&](uv_fs_t* request) noexcept {
        return uv_fs_mkdir(nullptr, request, name.c_str(), mode, nullptr);
    });
    if (code == UV_EEXIST)
        return stat(name, info) == 0 && directory(info) ? 0 : UV_EEXIST;
    return code;
}
inline int binary_flags(int flags) noexcept {
#ifdef O_BINARY
    flags |= O_BINARY;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    return flags;
}
inline int close_fd(uv_file descriptor) noexcept {
    return fs([descriptor](uv_fs_t* request) noexcept {
        return uv_fs_close(nullptr, request, descriptor, nullptr);
    });
}
struct Descriptor {
    uv_file value = -1;
    explicit Descriptor(uv_file fd = -1) noexcept : value(fd) {}
    Descriptor(Descriptor const&) = delete;
    ~Descriptor() {
        if (value >= 0)
            (void)close_fd(value);
    }
    int close() noexcept {
        return close_fd(std::exchange(value, -1));
    }
};
struct Temporary {
    uv_fs_t creation{};
    Descriptor descriptor;
    bool created = false;
    Temporary() = default;
    Temporary(Temporary const&) = delete;
    int open(std::string const& pattern) noexcept {
        const int code = uv_fs_mkstemp(nullptr, &creation, pattern.c_str(), nullptr);
        if (code >= 0) {
            descriptor.value = code;
            created = true;
        }
        return code;
    }
    int remove() noexcept {
        if (!created)
            return 0;
        created = false;
        const auto code = fs([this](uv_fs_t* request) noexcept {
            return uv_fs_unlink(nullptr, request, creation.path, nullptr);
        });
        return code == UV_ENOENT ? 0 : code;
    }
    ~Temporary() {
        if (descriptor.value >= 0)
            (void)descriptor.close();
        (void)remove();
        uv_fs_req_cleanup(&creation);
    }
};
inline int lock(uv_file fd, bool acquire) noexcept {
#ifdef _WIN32
    if (acquire) {
        auto size = _lseeki64(fd, 0, SEEK_END);
        if (size < 0)
            return errno;
        if (size == 0 && _write(fd, "\0", 1) != 1)
            return errno;
    }
    if (_lseeki64(fd, 0, SEEK_SET) < 0)
        return errno;
    return _locking(fd, acquire ? _LK_LOCK : _LK_UNLCK, 1) == 0 ? 0 : errno;
#else
    int result;
    do {
        result = flock(fd, acquire ? LOCK_EX : LOCK_UN);
    } while (result < 0 && errno == EINTR);
    return result == 0 ? 0 : errno;
#endif
}
struct Lock {
    Descriptor descriptor;
    bool held = false;
    Lock() = default;
    Lock(Lock const&) = delete;
    ~Lock() {
        if (held)
            (void)lock(descriptor.value, false);
    }
    int release() noexcept {
        held = false;
        return lock(descriptor.value, false);
    }
};
struct Utf8 {
    unsigned left = 0, lower = 0x80, upper = 0xbf;
    bool valid = true;
    void consume(unsigned char byte) noexcept {
        if (!valid)
            return;
        if (left) {
            if (byte < lower || byte > upper) {
                valid = false;
                return;
            }
            --left;
            lower = 0x80;
            upper = 0xbf;
            return;
        }
        if (byte < 0x80)
            return;
        if (byte >= 0xc2 && byte <= 0xdf)
            left = 1;
        else if (byte >= 0xe0 && byte <= 0xef) {
            left = 2;
            if (byte == 0xe0)
                lower = 0xa0;
            if (byte == 0xed)
                upper = 0x9f;
        } else if (byte >= 0xf0 && byte <= 0xf4) {
            left = 3;
            if (byte == 0xf0)
                lower = 0x90;
            if (byte == 0xf4)
                upper = 0x8f;
        } else
            valid = false;
    }
};
inline Stage compare(std::string const& path, std::string_view expected) noexcept {
    const auto opened = fs([&](uv_fs_t* request) noexcept {
        int flags = O_RDONLY;
#ifdef O_NONBLOCK
        flags |= O_NONBLOCK;
#endif
        return uv_fs_open(nullptr, request, path.c_str(), binary_flags(flags), 0, nullptr);
    });
    if (opened < 0)
        return Stage::unreadable;
    Descriptor descriptor(opened);
    uv_fs_t metadata{};
    const auto inspected = uv_fs_fstat(nullptr, &metadata, descriptor.value, nullptr);
    const bool file = inspected == 0 && regular(metadata.statbuf);
    uv_fs_req_cleanup(&metadata);
    if (!file)
        return Stage::unreadable;
    std::array<char, 65536> bytes;
    Utf8 utf8;
    std::size_t offset = 0;
    bool equal = true;
    for (;;) {
        auto buffer = uv_buf_init(bytes.data(), static_cast<unsigned>(bytes.size()));
        const auto count = fs([&](uv_fs_t* request) noexcept {
            return uv_fs_read(nullptr, request, descriptor.value, &buffer, 1, -1, nullptr);
        });
        if (count == UV_EINTR)
            continue;
        if (count < 0)
            return Stage::unreadable;
        if (count == 0)
            break;
        const auto length = static_cast<std::size_t>(count);
        for (std::size_t index = 0; index < length; ++index)
            utf8.consume(static_cast<unsigned char>(bytes[index]));
        if (length > expected.size() - offset) {
            equal = false;
            offset = expected.size();
        } else {
            if (expected.compare(offset, length, bytes.data(), length) != 0)
                equal = false;
            offset += length;
        }
    }
    if (descriptor.close() < 0 || !utf8.valid || utf8.left)
        return Stage::unreadable;
    return equal && offset == expected.size() ? Stage::none : Stage::changed;
}
inline void error(State& state, Stage stage, int code, bool system = false) noexcept {
    state.result.stage = stage;
    state.result.system_error = system ? code : 0;
    state.result.uv_error = system ? 0 : code;
}
inline void transaction(State& state, Temporary& temporary) {
    const auto& input = state.request;
    if (input.create_parents)
        if (auto code = mkdirs(native_path(state.parent), 0777)) {
            error(state, Stage::parent_create, code);
            return;
        }
    uv_stat_t info{};
    auto code = stat(state.parent, info);
    if (code < 0 || !directory(info)) {
        error(state, Stage::parent_kind, UV_ENOTDIR);
        return;
    }
    if ((code = temporary.open(state.temporary_pattern)) < 0) {
        error(state, Stage::temporary_open, code);
        return;
    }
    auto bytes = input.native_payload ? file_buffer::view(input.planned)
                                      : std::string_view(input.replacement.value);
    for (std::size_t offset = 0; offset < bytes.size();) {
        auto buffer =
            uv_buf_init(const_cast<char*>(bytes.data() + offset),
                        static_cast<unsigned>(std::min<std::size_t>(bytes.size() - offset, 65536)));
        auto count = fs([&](uv_fs_t* request) noexcept {
            return uv_fs_write(nullptr, request, temporary.descriptor.value, &buffer, 1, -1,
                               nullptr);
        });
        if (count == UV_EINTR)
            continue;
        if (count <= 0) {
            error(state, Stage::temporary_write, count < 0 ? static_cast<int>(count) : UV_EIO);
            return;
        }
        offset += static_cast<std::size_t>(count);
    }
    if ((code = fs([&](uv_fs_t* request) noexcept {
             return uv_fs_fsync(nullptr, request, temporary.descriptor.value, nullptr);
         })) < 0) {
        error(state, Stage::temporary_sync, code);
        return;
    }
    if ((code = temporary.descriptor.close()) < 0) {
        error(state, Stage::temporary_close, code);
        return;
    }
    require(state.phase.dispatch<Phase::Event::Write>());
    code = stat(input.path.value, info);
    if (input.expected) {
        if (code == UV_ENOENT || code == UV_ENOTDIR || (code == 0 && !regular(info))) {
            error(state, Stage::disappeared, 0);
            return;
        }
        if (code < 0) {
            error(state, Stage::source_mode, code);
            return;
        }
        if (auto mismatch = compare(input.path.value,
                                    input.native_payload ? file_buffer::view(input.observed)
                                                         : std::string_view(input.expected->value));
            mismatch != Stage::none) {
            error(state, mismatch, 0);
            return;
        }
        if ((code = stat(input.path.value, info)) < 0) {
            error(state, Stage::source_mode, code);
            return;
        }
        if ((code = fs([&](uv_fs_t* request) noexcept {
                 return uv_fs_chmod(nullptr, request, temporary.creation.path,
                                    static_cast<int>(info.st_mode & 07777), nullptr);
             })) < 0) {
            error(state, Stage::temporary_mode, code);
            return;
        }
    } else {
        if (code == 0) {
            error(state, Stage::appeared, 0);
            return;
        }
        if (code != UV_ENOENT && code != UV_ENOTDIR) {
            error(state, Stage::source_mode, code);
            return;
        }
    }
    require(state.phase.dispatch<Phase::Event::Validate>());
    code = fs([&](uv_fs_t* request) noexcept {
        return uv_fs_rename(nullptr, request, temporary.creation.path, input.path.value.c_str(),
                            nullptr);
    });
    if (code < 0) {
        error(state, Stage::replace, code);
        return;
    }
    state.result.applied = true;
    require(state.phase.dispatch<Phase::Event::Replace>());
#ifndef _WIN32
    code = fs([&](uv_fs_t* request) noexcept {
        return uv_fs_open(nullptr, request, state.parent.c_str(),
                          binary_flags(O_RDONLY | O_DIRECTORY), 0, nullptr);
    });
    if (code < 0) {
        error(state, Stage::directory_open, code);
        return;
    }
    Descriptor parent(code);
    if ((code = fs([&](uv_fs_t* request) noexcept {
             return uv_fs_fsync(nullptr, request, parent.value, nullptr);
         })) < 0) {
        error(state, Stage::directory_sync, code);
        return;
    }
    state.result.directory_synced = true;
    require(state.phase.dispatch<Phase::Event::Sync>());
    if ((code = parent.close()) < 0) {
        error(state, Stage::directory_close, code);
        return;
    }
#endif
}
inline void perform(State& state) {
    state.result.work_started = true;
    require(state.phase.dispatch<Phase::Event::Start>());
    auto& input = state.request;
    if (input.bucket >= 256 || input.path.value.find('\0') != std::string::npos ||
        input.lock_root.value.find('\0') != std::string::npos ||
        !native_path(input.path.value).is_absolute() ||
        !native_path(input.lock_root.value).is_absolute()) {
        error(state, Stage::invalid, UV_EINVAL);
        require(state.phase.dispatch<Phase::Event::Fail>());
        return;
    }
    if (auto code = mkdirs(native_path(input.lock_root.value), 0700)) {
        error(state, Stage::lock_directory, code);
        require(state.phase.dispatch<Phase::Event::Fail>());
        return;
    }
    Lock guard;
    const auto opened = fs([&](uv_fs_t* request) noexcept {
        return uv_fs_open(nullptr, request, state.lock_path.c_str(),
                          binary_flags(O_CREAT | O_RDWR | O_APPEND), 0666, nullptr);
    });
    if (opened < 0) {
        error(state, Stage::lock_open, opened);
        require(state.phase.dispatch<Phase::Event::Fail>());
        return;
    }
    guard.descriptor.value = opened;
    if (auto code = lock(opened, true)) {
        error(state, Stage::lock_acquire, code, true);
        require(state.phase.dispatch<Phase::Event::Fail>());
        return;
    }
    guard.held = true;
    Temporary temporary;
    transaction(state, temporary);
    if (temporary.descriptor.value >= 0)
        if (auto code = temporary.descriptor.close(); code < 0)
            error(state, Stage::temporary_close, code);
    if (auto code = temporary.remove(); code < 0)
        error(state, Stage::temporary_remove, code);
    if (auto code = guard.release())
        error(state, Stage::lock_release, code, true);
    if (auto code = guard.descriptor.close(); code < 0)
        error(state, Stage::lock_close, code);
    require(state.result.stage == Stage::none ? state.phase.dispatch<Phase::Event::Finish>()
                                              : state.phase.dispatch<Phase::Event::Fail>());
}
}
