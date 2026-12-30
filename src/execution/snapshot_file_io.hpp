#pragma once
#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "snapshot_ledger.hpp"
#include "pal_native/transfer.hpp"
#include "snapshot_file_failure.hpp"
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pal::native_v1::execution::snapshots::files {
// Business code moves the sole owning OpenWriter between an FF owner and
// an I/O work item. The syscall-facing descriptors and OpenSSL context
// never leave this value, and no access token survives that handoff.
template <class T> struct Outcome {
    Failure failure{};
    T value{};
};
inline Failure system_failure(FileStage stage, int error) noexcept {
    return {FileCode::system, stage, error, 0};
}
inline Failure system_failure(FileStage stage) noexcept {
    return system_failure(stage, errno);
}
inline Failure crypto_failure() noexcept {
    return {FileCode::crypto, FileStage::digest, 0, 0};
}
inline bool valid_identity(std::string_view id) noexcept {
    return id.size() == 32 && std::all_of(id.begin(), id.end(), [](char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
           });
}
inline std::string hex(std::span<unsigned char const> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (auto byte : bytes) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 15]);
    }
    return out;
}
inline Outcome<std::string> fresh_identity() {
    std::array<unsigned char, 16> bytes{};
    if (RAND_bytes(bytes.data(), bytes.size()) != 1)
        return {{FileCode::crypto, FileStage::identity}};
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    return {{}, hex(bytes)};
}
class Descriptor {
    int fd_ = -1;

  public:
    Descriptor() noexcept = default;
    explicit Descriptor(int fd) noexcept : fd_(fd) {}
    Descriptor(Descriptor const&) = delete;
    Descriptor& operator=(Descriptor const&) = delete;
    Descriptor(Descriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    Descriptor& operator=(Descriptor&&) = delete;
    ~Descriptor() {
        if (auto error = close())
            stdio::line(stderr, {"native snapshot descriptor cleanup failed (",
                                 std::to_string(error), ")"});
    }
    [[nodiscard]] int get() const noexcept {
        return fd_;
    }
    [[nodiscard]] int close() noexcept {
        if (fd_ < 0)
            return 0;
        // Do not retry close after EINTR: the OS may already have freed the
        // descriptor number for another file.
        return ::close(std::exchange(fd_, -1)) == 0 ? 0 : errno;
    }
};
struct DigestDeleter {
    void operator()(EVP_MD_CTX* value) const noexcept {
        EVP_MD_CTX_free(value);
    }
};
using Digest = std::unique_ptr<EVP_MD_CTX, DigestDeleter>;
struct OpenRequest {
    std::string root, identity, origin, coverage;
};
struct StreamRange;
class OpenWriter;
using Writer = std::unique_ptr<OpenWriter>;
using Opened = Outcome<Writer>;

class OpenWriter final {
    Descriptor directory_;
    Descriptor output_;
    Digest digest_;
    std::string root_, identity_, origin_, coverage_, pending_, final_;
    std::uint64_t size_ = 0;
    // These flags track exactly the names this effect created, not business
    // states. The FF slot's generated phase controls operation admission.
    bool owns_pending_ = true, owns_final_ = false;

    struct OpenedFile {
        explicit OpenedFile() = default;
    };

  public:
    OpenWriter(OpenedFile, Descriptor directory, Descriptor output, Digest digest,
               OpenRequest request)
        : directory_(transfer::move(directory)), output_(transfer::move(output)),
          digest_(transfer::move(digest)), root_(std::exchange(request.root, {})),
          identity_(std::exchange(request.identity, {})),
          origin_(std::exchange(request.origin, {})),
          coverage_(std::exchange(request.coverage, {})), pending_(identity_ + ".pending"),
          final_(identity_ + ".txt") {}

  private:
    [[nodiscard]] int remove_owned(char const* name, bool* owned) noexcept {
        if (!*owned)
            return 0;
        if (::unlinkat(directory_.get(), name, 0) == 0 || errno == ENOENT) {
            *owned = false;
            return 0;
        }
        return errno;
    }
    [[nodiscard]] int cleanup() noexcept {
        int result = output_.close();
        auto pending = remove_owned(pending_.c_str(), &owns_pending_);
        auto final = remove_owned(final_.c_str(), &owns_final_);
        return result ? result : pending ? pending : final;
    }
    [[nodiscard]] Failure fail(Failure failure) noexcept {
        failure.cleanup_error = cleanup();
        return failure;
    }
    static bool root_valid(std::string_view root) noexcept {
        return !root.empty() && root.front() == '/' && root.back() != '/' &&
               root.find('\0') == std::string_view::npos;
    }

  public:
    OpenWriter(OpenWriter const&) = delete;
    OpenWriter& operator=(OpenWriter const&) = delete;
    ~OpenWriter() {
        if (auto error = cleanup())
            stdio::line(stderr, {"native snapshot unpublished file cleanup failed (",
                                 std::to_string(error), ")"});
    }
    static Opened open(OpenRequest request) {
        if (!valid_identity(request.identity) || !root_valid(request.root))
            return {{FileCode::invalid, FileStage::open}};
        std::error_code parents_error;
        std::filesystem::create_directories(std::filesystem::path(request.root).parent_path(),
                                            parents_error);
        if (parents_error)
            return {system_failure(FileStage::directory, parents_error.value())};
        if (::mkdir(request.root.c_str(), 0700) != 0 && errno != EEXIST)
            return {system_failure(FileStage::directory)};
        Descriptor directory(::pal::native_v1::posix::open_file(
            request.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (directory.get() < 0)
            return {system_failure(FileStage::directory)};
        return open_in(transfer::move(directory), transfer::move(request));
    }
    static Opened open_in(Descriptor directory, OpenRequest request) {
        if (directory.get() < 0 || !valid_identity(request.identity) || !root_valid(request.root))
            return {{FileCode::invalid, FileStage::open}};
        Digest digest(EVP_MD_CTX_new());
        if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1)
            return {crypto_failure()};
        auto pending = request.identity + ".pending";
        Descriptor file(::pal::native_v1::posix::open_at(
            directory.get(), pending.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
            0600));
        if (file.get() < 0)
            return {system_failure(FileStage::open)};
        return {{},
                std::make_unique<OpenWriter>(OpenedFile{}, transfer::move(directory),
                                             transfer::move(file), transfer::move(digest),
                                             transfer::move(request))};
    }
    // Each append consumes its prior owner. Any failure explicitly aborts
    // that capture, so an incomplete or incorrectly hashed copy cannot publish.
  private:
    // The streaming path holds the sole owner across chunks. Both entry points
    // report a failed append only after cleanup, without returning a writer.
    friend Opened append_streams(Writer, std::vector<StreamRange>);
    friend Outcome<Ref> copy_staged(int, int, std::string, Ref) noexcept;
    [[nodiscard]] Failure write_chunk(std::string_view bytes) noexcept {
        if (bytes.size() > std::numeric_limits<std::uint64_t>::max() - size_)
            return fail({FileCode::overflow, FileStage::write});
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            auto count = std::min(bytes.size() - offset, static_cast<std::size_t>(SSIZE_MAX));
            auto wrote = ::write(output_.get(), bytes.data() + offset, count);
            if (wrote < 0 && errno == EINTR)
                continue;
            if (wrote < 0)
                return fail(system_failure(FileStage::write));
            if (!wrote)
                return fail(system_failure(FileStage::write, EIO));
            offset += static_cast<std::size_t>(wrote);
        }
        if (EVP_DigestUpdate(digest_.get(), bytes.data(), bytes.size()) != 1)
            return fail(crypto_failure());
        size_ += bytes.size();
        return {};
    }

  public:
    static Opened append(Writer writer, std::string bytes) noexcept {
        if (!writer)
            return {{FileCode::invalid, FileStage::write}};
        auto result = writer->write_chunk(bytes);
        if (!result.ok())
            return {result};
        return {{}, transfer::move(writer)};
    }
    static Outcome<Ref> finish(Writer writer) {
        if (!writer)
            return {{FileCode::invalid, FileStage::publish}};
        // Prepare the result before publishing a name. No allocation follows
        // relinquishing the final-name ownership.
        std::array<unsigned char, 32> hash{};
        unsigned int count = 0;
        if (EVP_DigestFinal_ex(writer->digest_.get(), hash.data(), &count) != 1 ||
            count != hash.size())
            return {writer->fail(crypto_failure())};
        Ref ref{writer->identity_, writer->root_ + "/" + writer->final_,
                hex(hash),         writer->size_,
                writer->origin_,   writer->coverage_};
        if (::fchmod(writer->output_.get(), 0400) != 0)
            return {writer->fail(system_failure(FileStage::mode))};
        if (::fsync(writer->output_.get()) != 0)
            return {writer->fail(system_failure(FileStage::sync_file))};
        if (auto error = writer->output_.close())
            return {writer->fail(system_failure(FileStage::close_file, error))};
        if (::linkat(writer->directory_.get(), writer->pending_.c_str(), writer->directory_.get(),
                     writer->final_.c_str(), 0) != 0)
            return {writer->fail(system_failure(FileStage::publish))};
        writer->owns_final_ = true;
        if (auto error = writer->remove_owned(writer->pending_.c_str(), &writer->owns_pending_))
            return {writer->fail(system_failure(FileStage::remove_pending, error))};
        if (::fsync(writer->directory_.get()) != 0)
            return {writer->fail(system_failure(FileStage::sync_directory))};
        writer->owns_final_ = false;
        return {{}, transfer::move(ref)};
    }
    static Failure abort(Writer writer) noexcept {
        if (!writer)
            return {FileCode::invalid, FileStage::unlink};
        if (auto error = writer->cleanup())
            return system_failure(FileStage::unlink, error);
        return {};
    }
};
// A retirement effect consumes only immutable ticket/ref values. The
// caller settles the exact ticket on the FF ledger after observing this.
inline Failure remove_snapshot(std::string root, Ref ref) {
    if (!valid_identity(ref.id) || ref.path != root + "/" + ref.id + ".txt" ||
        root.find('\0') != std::string::npos)
        return {FileCode::invalid, FileStage::unlink};
    Descriptor directory(::pal::native_v1::posix::open_file(
        root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (directory.get() < 0)
        return errno == ENOENT ? Failure{} : system_failure(FileStage::directory);
    auto name = ref.id + ".txt";
    struct stat details{};
    if (::fstatat(directory.get(), name.c_str(), &details, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT ? Failure{} : system_failure(FileStage::unlink);
    if (!S_ISREG(details.st_mode))
        return {FileCode::invalid, FileStage::unlink};
    if (::unlinkat(directory.get(), name.c_str(), 0) != 0 && errno != ENOENT)
        return system_failure(FileStage::unlink);
    return {};
}
}
