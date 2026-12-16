#pragma once
#include "values.hpp"
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pal::native_v1::persistence {
static_assert(sizeof(off_t) >= 8, "resident journal requires 64-bit file offsets");
constexpr char head_name[] = "resident_state.v2.head";
constexpr char legacy_base[] = "resident_checkpoint.json",
               legacy_journal[] = "resident_journal.jsonl";
inline Failure io_failure(int error = errno, Extent extent = Extent::not_applied) noexcept {
    return {Code::io, error, extent};
}
class Descriptor {
    int fd_ = -1;

  public:
    Descriptor() = default;
    explicit Descriptor(int fd) noexcept : fd_(fd) {}
    Descriptor(Descriptor const&) = delete;
    Descriptor& operator=(Descriptor const&) = delete;
    Descriptor(Descriptor&& x) noexcept : fd_(std::exchange(x.fd_, -1)) {}
    Descriptor& operator=(Descriptor&& x) noexcept {
        if (this != &x) {
            (void)close();
            fd_ = std::exchange(x.fd_, -1);
        }
        return *this;
    }
    ~Descriptor() {
        (void)close();
    }
    [[nodiscard]] int get() const noexcept {
        return fd_;
    }
    [[nodiscard]] bool valid() const noexcept {
        return fd_ >= 0;
    }
    [[nodiscard]] int close() noexcept {
        if (fd_ < 0)
            return 0;
        return ::close(std::exchange(fd_, -1)) == 0 ? 0 : errno;
    }
};
inline Outcome<Descriptor> open_child(int parent, char const* name, bool create) {
    Descriptor child(::openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (child.valid())
        return {{}, std::move(child)};
    if (errno != ENOENT || !create)
        return errno == ENOENT ? Outcome<Descriptor>{} : Outcome<Descriptor>{io_failure()};
    if (::mkdirat(parent, name, 0700) != 0 && errno != EEXIST)
        return {io_failure()};
    if (::fsync(parent) != 0)
        return {io_failure()};
    child = Descriptor(::openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    return child.valid() ? Outcome<Descriptor>{{}, std::move(child)}
                         : Outcome<Descriptor>{io_failure()};
}
inline Outcome<Descriptor> directory(std::string root, bool write) {
    if (root.empty() || root.find('\0') != std::string::npos)
        return {{Code::invalid}};
    Descriptor parent(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!parent.valid())
        return errno == ENOENT && !write ? Outcome<Descriptor>{}
                                         : Outcome<Descriptor>{io_failure()};
    auto data = open_child(parent.get(), "data", write);
    if (!data.failure.ok() || !data.value.valid())
        return data;
    auto core = open_child(data.value.get(), "core", write);
    if (!core.failure.ok() || !core.value.valid())
        return core;
    // Same directory-inode fence as the portable legacy and mapped writers.
    // No sidecar file is created by a read-only recovery inspection.
    if (::flock(core.value.get(), (write ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
        return errno == EWOULDBLOCK || errno == EAGAIN ? Outcome<Descriptor>{{Code::busy, errno}}
                                                       : Outcome<Descriptor>{io_failure()};
    return core;
}
inline Outcome<bool> entry_exists(int directory, char const* name) {
    struct stat status{};
    if (::fstatat(directory, name, &status, AT_SYMLINK_NOFOLLOW) == 0)
        return {{}, true};
    if (errno == ENOENT)
        return {{}, false};
    return {io_failure()};
}
inline Outcome<bool> legacy_exists(int directory) {
    if (directory < 0)
        return {{}, false};
    auto base = entry_exists(directory, legacy_base);
    if (!base.failure.ok() || base.value)
        return base;
    return entry_exists(directory, legacy_journal);
}
inline Outcome<bool> generation_exists(int dir) {
    if (dir < 0)
        return {{}, false};
    int duplicate = ::openat(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (duplicate < 0)
        return {io_failure()};
    auto* stream = ::fdopendir(duplicate);
    if (!stream) {
        auto failure = io_failure();
        (void)::close(duplicate);
        return {failure};
    }
    constexpr std::string_view prefix = "resident_state.v2.", suffix = ".log";
    bool found = false;
    int error = 0;
    while (true) {
        errno = 0;
        auto* entry = ::readdir(stream);
        if (!entry) {
            error = errno;
            break;
        }
        std::string_view name(entry->d_name);
        if (name.size() == prefix.size() + 64 + suffix.size() && name.starts_with(prefix) &&
            name.ends_with(suffix) &&
            std::all_of(name.begin() + prefix.size(), name.begin() + prefix.size() + 64,
                        [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) {
            found = true;
            break;
        }
    }
    if (::closedir(stream) != 0 && !error)
        error = errno;
    return error ? Outcome<bool>{io_failure(error)} : Outcome<bool>{{}, found};
}
inline std::string log_name(Hash generation) {
    return "resident_state.v2." + hex(generation) + ".log";
}
inline bool write_all(int fd, std::span<unsigned char const> bytes, std::uint64_t offset) noexcept {
    std::size_t done = 0;
    while (done < bytes.size()) {
        auto count = ::pwrite(fd, bytes.data() + done, bytes.size() - done,
                              static_cast<off_t>(offset + done));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            if (!count)
                errno = EIO;
            return false;
        }
        done += static_cast<std::size_t>(count);
    }
    return true;
}
inline bool read_all(int fd, std::span<unsigned char> bytes) noexcept {
    std::size_t done = 0;
    while (done < bytes.size()) {
        auto count =
            ::pread(fd, bytes.data() + done, bytes.size() - done, static_cast<off_t>(done));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            if (!count)
                errno = EIO;
            return false;
        }
        done += static_cast<std::size_t>(count);
    }
    return true;
}
inline Outcome<std::optional<Head>> read_head(int dir, Key const& key) {
    if (dir < 0)
        return {};
    Descriptor input(::openat(dir, head_name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!input.valid())
        return errno == ENOENT ? Outcome<std::optional<Head>>{}
                               : Outcome<std::optional<Head>>{io_failure()};
    struct stat info{};
    if (::fstat(input.get(), &info) != 0)
        return {io_failure()};
    if (!S_ISREG(info.st_mode) || info.st_size != head_size)
        return {{Code::invalid}};
    Bytes bytes(head_size);
    if (!read_all(input.get(), bytes))
        return {io_failure()};
    auto result = decode_head(key, std::move(bytes));
    if (!result.failure.ok())
        return {result.failure};
    return {{}, result.value};
}
struct Fingerprint {
    std::uint64_t device = 0, inode = 0, size = 0;
    std::int64_t mseconds = 0, mnano = 0, cseconds = 0, cnano = 0;
    bool operator==(Fingerprint const&) const = default;
};
inline Outcome<Fingerprint> fingerprint(int file, std::uint64_t minimum) {
    struct stat info{};
    if (::fstat(file, &info) != 0)
        return {io_failure()};
    if (!S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) < minimum)
        return {{Code::invalid}};
#ifdef __APPLE__
    auto m = info.st_mtimespec, c = info.st_ctimespec;
#else
    auto m = info.st_mtim, c = info.st_ctim;
#endif
    return {{},
            {static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino),
             static_cast<std::uint64_t>(info.st_size), m.tv_sec, m.tv_nsec, c.tv_sec, c.tv_nsec}};
}
class Mapping {
    void* data_ = MAP_FAILED;
    std::size_t size_ = 0;

  public:
    Mapping(int fd, std::size_t size)
        : data_(::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0)), size_(size) {}
    Mapping(Mapping const&) = delete;
    Mapping& operator=(Mapping const&) = delete;
    ~Mapping() {
        if (data_ != MAP_FAILED)
            (void)::munmap(data_, size_);
    }
    bool valid() const noexcept {
        return data_ != MAP_FAILED;
    }
    // Only synchronous decoding borrows this encrypted mapping under the read fence.
    std::span<unsigned char const> bytes() const noexcept {
        return {static_cast<unsigned char const*>(data_), size_};
    }
};
struct Loaded {
    Json indexed;
    Fingerprint fingerprint;
};
inline Outcome<Loaded> replay(int dir, Key const& key, Head head) {
    auto name = log_name(head.generation);
    Descriptor file(::openat(dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (!file.valid())
        return {io_failure()};
    auto stamp = fingerprint(file.get(), head.extent);
    if (!stamp.failure.ok())
        return {stamp.failure};
    if (head.extent > std::numeric_limits<std::size_t>::max())
        return {{Code::overflow}};
    Mapping mapping(file.get(), head.extent);
    if (!mapping.valid())
        return {io_failure()};
    auto bytes = mapping.bytes();
    Json indexed;
    Hash prior{};
    std::uint64_t sequence = 0;
    while (!bytes.empty()) {
        auto decoded = open_record(key, head.generation, bytes);
        if (!decoded.failure.ok())
            return {decoded.failure};
        auto record = std::move(decoded.value.record);
        if (!record.sequence || !equal_hash(record.prior, prior) || record.sequence > head.sequence)
            return {{Code::invalid}};
        auto value = decode_value(std::move(record.payload));
        if (!value.failure.ok())
            return {value.failure};
        if (!sequence) {
            if (record.kind != RecordKind::base || record.previous != 0 ||
                !identity(value.value, true))
                return {{Code::invalid}};
            indexed = std::move(value.value);
        } else {
            if (record.kind != RecordKind::delta || record.previous != sequence ||
                record.sequence != sequence + 1)
                return {{Code::invalid}};
            auto hash = spec(indexed);
            if (!apply(indexed, std::move(value.value)) || !identity(indexed, true) ||
                spec(indexed) != hash)
                return {{Code::invalid}};
        }
        sequence = record.sequence;
        prior = decoded.value.digest;
        bytes = bytes.subspan(decoded.value.consumed);
    }
    if (sequence != head.sequence || !equal_hash(prior, head.tail))
        return {{Code::authentication}};
    // Validate logical order and identity before any restored state becomes live.
    if (!validate_indexed(indexed))
        return {{Code::invalid}};
    return {{}, {std::move(indexed), stamp.value}};
}
struct HeadSync {
    static int sync(int directory) noexcept {
        return ::fsync(directory);
    }
};
template <class Sync = HeadSync> inline Failure publish_head(int dir, Key const& key, Head head) {
    auto encoded = encode_head(key, head);
    if (!encoded.failure.ok())
        return encoded.failure;
    auto nonce = random_hash();
    if (!nonce.failure.ok())
        return nonce.failure;
    auto name = std::string(".resident_state.v2.head.") + hex(nonce.value) + ".tmp";
    Descriptor output(
        ::openat(dir, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return io_failure();
    Failure failure;
    if (!write_all(output.get(), encoded.value, 0) || ::fsync(output.get()) != 0)
        failure = io_failure();
    if (auto error = output.close(); error && failure.ok())
        failure = io_failure(error);
    if (failure.ok() && ::renameat(dir, name.c_str(), dir, head_name) != 0)
        failure = io_failure();
    if (!failure.ok()) {
        if (::unlinkat(dir, name.c_str(), 0) != 0 && errno != ENOENT)
            failure.cleanup = errno;
        return failure;
    }
    if (Sync::sync(dir) != 0)
        return {Code::uncertain, errno, Extent::unknown};
    return {};
}
struct Published {
    Head head;
    Fingerprint fingerprint;
    std::uint64_t bytes;
};
template <class Sync = HeadSync>
inline Outcome<Published> publish(int dir, Key const& key, std::optional<Head> old, Record record,
                                  bool rebase) {
    // A base generation is never overwritten. A tail may be trimmed only
    // above the authenticated committed extent, while the exclusive fence holds.
    Hash generation{};
    if (rebase) {
        auto fresh = random_hash();
        if (!fresh.failure.ok())
            return {fresh.failure};
        generation = fresh.value;
    } else {
        if (!old)
            return {{Code::invalid}};
        generation = old->generation;
    }
    auto packed = seal(key, generation, std::move(record));
    if (!packed.failure.ok())
        return {packed.failure};
    auto offset = rebase ? 0 : old->extent;
    if (packed.value.bytes.size() > max_extent - offset)
        return {{Code::overflow}};
    auto name = log_name(generation);
    Descriptor output(::openat(
        dir, name.c_str(),
        O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | (rebase ? O_CREAT | O_EXCL : 0), 0600));
    if (!output.valid())
        return {io_failure()};
    Failure failure;
    auto before = fingerprint(output.get(), offset);
    if (!before.failure.ok())
        failure = before.failure;
    if (failure.ok() && before.value.size != offset && ::ftruncate(output.get(), offset) != 0)
        failure = io_failure();
    if (failure.ok() &&
        (!write_all(output.get(), packed.value.bytes, offset) || ::fsync(output.get()) != 0))
        failure = io_failure();
    auto extent = offset + packed.value.bytes.size();
    auto after = fingerprint(output.get(), extent);
    if (failure.ok() && !after.failure.ok())
        failure = after.failure;
    if (auto error = output.close(); error && failure.ok())
        failure = io_failure(error);
    if (failure.ok() && rebase && ::fsync(dir) != 0)
        failure = io_failure();
    Head head{generation, read64(packed.value.bytes, 16), extent, packed.value.digest};
    if (failure.ok())
        failure = publish_head<Sync>(dir, key, head);
    if (!failure.ok()) {
        if (rebase && failure.extent == Extent::not_applied &&
            ::unlinkat(dir, name.c_str(), 0) != 0 && errno != ENOENT)
            failure.cleanup = errno;
        return {failure};
    }
    Published result{head, after.value, packed.value.bytes.size() + head_size};
    if (rebase && old) {
        auto retired = log_name(old->generation);
        if (::unlinkat(dir, retired.c_str(), 0) != 0 && errno != ENOENT)
            return {{Code::cleanup, errno, Extent::committed}, std::move(result)};
        if (::fsync(dir) != 0)
            return {{Code::cleanup, errno, Extent::committed}, std::move(result)};
    }
    return {{Code::ok, 0, Extent::committed}, std::move(result)};
}
}
