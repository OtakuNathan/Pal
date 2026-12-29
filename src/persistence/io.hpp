#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "values.hpp"
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include "../include/pal_native/interop/posix/mapping.hpp"
#include <sys/stat.h>
#include <unistd.h>

namespace pal::native_v1::persistence {
static_assert(sizeof(off_t) >= 8, "resident journal requires 64-bit file offsets");
constexpr char head_name[] = "resident_state.v2.head";
constexpr char legacy_base[] = "resident_checkpoint.json",
               legacy_journal[] = "resident_journal.jsonl";
inline Failure io_failure(int error, Extent extent) noexcept {
    return {Code::io, error, extent};
}
inline Failure io_failure(int error) noexcept {
    return io_failure(error, Extent::not_applied);
}
inline Failure io_failure() noexcept {
    return io_failure(errno);
}
class Descriptor {
    int fd_ = -1;

  public:
    Descriptor() = default;
    explicit Descriptor(int fd) noexcept : fd_(fd) {}
    Descriptor(Descriptor const&) = delete;
    Descriptor& operator=(Descriptor const&) = delete;
    Descriptor(Descriptor&& x) noexcept : fd_(std::exchange(x.fd_, -1)) {}
    // As with destruction, explicitly close first if the caller needs a receipt.
    void reset(Descriptor next) noexcept {
        (void)close();
        fd_ = std::exchange(next.fd_, -1);
    }
    [[nodiscard]] Descriptor take() noexcept {
        return Descriptor(std::exchange(fd_, -1));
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
    Descriptor child(posix::open_at(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (child.valid())
        return {{}, transfer::move(child)};
    if (errno != ENOENT || !create)
        return errno == ENOENT ? Outcome<Descriptor>{} : Outcome<Descriptor>{io_failure()};
    if (::mkdirat(parent, name, 0700) != 0 && errno != EEXIST)
        return {io_failure()};
    if (::fsync(parent) != 0)
        return {io_failure()};
    Descriptor created(
        posix::open_at(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    return created.valid() ? Outcome<Descriptor>{{}, transfer::move(created)}
                           : Outcome<Descriptor>{io_failure()};
}
inline Outcome<Descriptor> directory(std::string root, bool write) {
    if (root.empty() || root.find('\0') != std::string::npos)
        return {{Code::invalid}};
    Descriptor parent(
        posix::open_file(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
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
    int duplicate = posix::open_at(dir, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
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
inline bool write_bytes(int fd, std::span<std::byte const> bytes, std::uint64_t offset) noexcept {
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
inline bool write_all(int fd, std::span<unsigned char const> bytes, std::uint64_t offset) noexcept {
    return write_bytes(fd, std::as_bytes(bytes), offset);
}
inline bool write_text(int fd, std::string_view text, std::uint64_t offset) noexcept {
    return write_bytes(fd, std::as_bytes(std::span(text)), offset);
}
inline bool read_bytes(int fd, std::span<std::byte> bytes) noexcept {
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
inline bool read_all(int fd, std::span<unsigned char> bytes) noexcept {
    return read_bytes(fd, std::as_writable_bytes(bytes));
}
inline Outcome<std::optional<Head>> read_head(int dir, Key const* key) {
    if (dir < 0)
        return {};
    Descriptor input(
        posix::open_at(dir, head_name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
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
    auto result = key->decode_head(transfer::move(bytes));
    if (!result.failure.ok())
        return {result.failure};
    return {{}, result.value};
}
struct Fingerprint {
    std::uint64_t device = 0, inode = 0, size = 0;
    std::int64_t mseconds = 0, mnano = 0, cseconds = 0, cnano = 0;
    friend bool operator==(Fingerprint, Fingerprint) = default;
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
    unsigned char* data_;
    std::size_t size_ = 0;

  public:
    Mapping(int fd, std::size_t size)
        : data_(static_cast<unsigned char*>(::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0))),
          size_(size) {}
    Mapping(Mapping const&) = delete;
    Mapping& operator=(Mapping const&) = delete;
    ~Mapping() {
        if (valid())
            (void)::munmap(data_, size_);
    }
    bool valid() const noexcept {
        return data_ != posix::failed_mapping<unsigned char>();
    }
    // Only synchronous decoding borrows this encrypted mapping under the read fence.
    std::span<unsigned char const> bytes() const noexcept {
        return {data_, size_};
    }
};
struct Loaded {
    Json indexed;
    Fingerprint fingerprint;
};
inline Outcome<Loaded> replay(int dir, Key const* key, Head head) {
    auto name = log_name(head.generation);
    Descriptor file(
        posix::open_at(dir, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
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
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        auto decoded = key->open_record(head.generation, bytes.subspan(offset));
        if (!decoded.failure.ok())
            return {decoded.failure};
        auto* record = &decoded.value.record;
        if (!record->sequence || !equal_hash(record->prior, prior) ||
            record->sequence > head.sequence)
            return {{Code::invalid}};
        auto value = decode_value(std::exchange(record->payload, {}));
        if (!value.failure.ok())
            return {value.failure};
        if (!sequence) {
            if (record->kind != RecordKind::base || record->previous != 0 ||
                !identity(&value.value, true))
                return {{Code::invalid}};
            indexed.swap(value.value);
        } else {
            if (record->kind != RecordKind::delta || record->previous != sequence ||
                record->sequence != sequence + 1)
                return {{Code::invalid}};
            auto hash = spec(&indexed);
            if (!apply(&indexed, transfer::move(value).value) || !identity(&indexed, true) ||
                spec(&indexed) != hash)
                return {{Code::invalid}};
        }
        sequence = record->sequence;
        std::copy_n(decoded.value.digest.begin(), prior.size(), prior.begin());
        offset += decoded.value.consumed;
    }
    if (sequence != head.sequence || !equal_hash(prior, head.tail))
        return {{Code::authentication}};
    // Validate logical order and identity before any restored state becomes live.
    if (!validate_indexed(&indexed))
        return {{Code::invalid}};
    return {{}, {transfer::move(indexed), stamp.value}};
}
struct HeadSync {
    static int sync(int directory) noexcept {
        return ::fsync(directory);
    }
};
template <class Sync = HeadSync> inline Failure publish_head(int dir, Key const* key, Head head) {
    auto encoded = key->encode_head(head);
    if (!encoded.failure.ok())
        return encoded.failure;
    auto nonce = random_hash();
    if (!nonce.failure.ok())
        return nonce.failure;
    auto name = std::string(".resident_state.v2.head.") + hex(nonce.value) + ".tmp";
    Descriptor output(posix::open_at(dir, name.c_str(),
                                     O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return io_failure();
    std::optional<Failure> failure;
    if (!write_all(output.get(), encoded.value, 0) || ::fsync(output.get()) != 0)
        failure.emplace(io_failure());
    if (auto error = output.close(); error && !failure)
        failure.emplace(io_failure(error));
    if (!failure && ::renameat(dir, name.c_str(), dir, head_name) != 0)
        failure.emplace(io_failure());
    if (failure.has_value()) {
        if (::unlinkat(dir, name.c_str(), 0) != 0 && errno != ENOENT)
            failure->cleanup = errno;
        return *failure;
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
inline Outcome<Published> publish(int dir, Key const* key, std::optional<Head> old, Record record,
                                  bool rebase) {
    // A base generation is never overwritten. A tail may be trimmed only
    // above the authenticated committed extent, while the exclusive fence holds.
    if (!rebase && !old)
        return {{Code::invalid}};
    auto selected = rebase ? random_hash() : Outcome<Hash>{{}, old->generation};
    if (!selected.failure.ok())
        return {selected.failure};
    auto generation = selected.value;
    auto packed = key->seal(generation, transfer::move(record));
    if (!packed.failure.ok())
        return {packed.failure};
    auto offset = rebase ? 0 : old->extent;
    if (offset > max_extent || packed.value.bytes.size() > max_extent - offset)
        return {{Code::overflow}};
    auto name = log_name(generation);
    Descriptor output(posix::open_at(
        dir, name.c_str(),
        O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | (rebase ? O_CREAT | O_EXCL : 0), 0600));
    if (!output.valid())
        return {io_failure()};
    std::optional<Failure> failure;
    auto before = fingerprint(output.get(), offset);
    if (!before.failure.ok())
        failure.emplace(before.failure);
    if (!failure && before.value.size != offset &&
        ::ftruncate(output.get(), static_cast<off_t>(offset)) != 0)
        failure.emplace(io_failure());
    if (!failure &&
        (!write_all(output.get(), packed.value.bytes, offset) || ::fsync(output.get()) != 0))
        failure.emplace(io_failure());
    auto extent = offset + packed.value.bytes.size();
    auto after = fingerprint(output.get(), extent);
    if (!failure && !after.failure.ok())
        failure.emplace(after.failure);
    if (auto error = output.close(); error && !failure)
        failure.emplace(io_failure(error));
    if (!failure && rebase && ::fsync(dir) != 0)
        failure.emplace(io_failure());
    Head head{generation, read64(packed.value.bytes, 16), extent, packed.value.digest};
    if (!failure) {
        auto published = publish_head<Sync>(dir, key, head);
        if (!published.ok())
            failure.emplace(published);
    }
    if (failure.has_value()) {
        if (rebase && failure->extent == Extent::not_applied &&
            ::unlinkat(dir, name.c_str(), 0) != 0 && errno != ENOENT)
            failure->cleanup = errno;
        return {*failure};
    }
    Published result{head, after.value, packed.value.bytes.size() + head_size};
    if (rebase && old) {
        auto retired = log_name(old->generation);
        if (::unlinkat(dir, retired.c_str(), 0) != 0 && errno != ENOENT)
            return {{Code::cleanup, errno, Extent::committed}, result};
        if (::fsync(dir) != 0)
            return {{Code::cleanup, errno, Extent::committed}, result};
    }
    return {{Code::ok, 0, Extent::committed}, result};
}
}
