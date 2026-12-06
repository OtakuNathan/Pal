#pragma once
#include "snapshot_ledger.hpp"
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
enum class FileCode { ok, invalid, system, crypto, overflow };
enum class FileStage {
    none,
    directory,
    identity,
    open,
    digest,
    write,
    mode,
    sync_file,
    close_file,
    publish,
    remove_pending,
    sync_directory,
    unlink,
    scan,
    close_directory,
    source_open,
    source_range,
    source_read,
    source_close,
    preview_open,
    preview_read,
    preview_size,
    preview_close
};
struct Failure {
    FileCode code = FileCode::ok;
    FileStage stage = FileStage::none;
    int system_error = 0;
    int cleanup_error = 0;
    [[nodiscard]] bool ok() const noexcept {
        return code == FileCode::ok;
    }
};
template <class T> struct Outcome {
    Failure failure{};
    T value{};
};
inline Failure system_failure(FileStage stage, int error = errno) noexcept {
    return {FileCode::system, stage, error, 0};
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
            std::fprintf(stderr, "native snapshot descriptor cleanup failed (%d)\n", error);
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

    OpenWriter(Descriptor directory, Descriptor output, Digest digest, OpenRequest request)
        : directory_(std::move(directory)), output_(std::move(output)), digest_(std::move(digest)),
          root_(std::move(request.root)), identity_(std::move(request.identity)),
          origin_(std::move(request.origin)), coverage_(std::move(request.coverage)),
          pending_(identity_ + ".pending"), final_(identity_ + ".txt") {}

    [[nodiscard]] int remove_owned(std::string const& name, bool& owned) noexcept {
        if (!owned)
            return 0;
        if (::unlinkat(directory_.get(), name.c_str(), 0) == 0 || errno == ENOENT) {
            owned = false;
            return 0;
        }
        return errno;
    }
    [[nodiscard]] int cleanup() noexcept {
        int result = output_.close();
        auto pending = remove_owned(pending_, owns_pending_);
        auto final = remove_owned(final_, owns_final_);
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
            std::fprintf(stderr, "native snapshot unpublished file cleanup failed (%d)\n", error);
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
        Descriptor directory(
            ::open(request.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (directory.get() < 0)
            return {system_failure(FileStage::directory)};
        Digest digest(EVP_MD_CTX_new());
        if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1)
            return {crypto_failure()};
        auto pending = request.identity + ".pending";
        Descriptor file(::openat(directory.get(), pending.c_str(),
                                 O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (file.get() < 0)
            return {system_failure(FileStage::open)};
        return {{},
                Writer(new OpenWriter(std::move(directory), std::move(file), std::move(digest),
                                      std::move(request)))};
    }
    // Each append consumes its prior owner. Any failure explicitly aborts
    // that capture, so an incomplete or incorrectly hashed copy cannot publish.
    static Opened append(Writer writer, std::string bytes) noexcept {
        if (!writer)
            return {{FileCode::invalid, FileStage::write}};
        if (bytes.size() > std::numeric_limits<std::uint64_t>::max() - writer->size_)
            return {writer->fail({FileCode::overflow, FileStage::write})};
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            auto count = std::min(bytes.size() - offset, static_cast<std::size_t>(SSIZE_MAX));
            auto wrote = ::write(writer->output_.get(), bytes.data() + offset, count);
            if (wrote < 0 && errno == EINTR)
                continue;
            if (wrote < 0)
                return {writer->fail(system_failure(FileStage::write))};
            if (!wrote)
                return {writer->fail(system_failure(FileStage::write, EIO))};
            offset += static_cast<std::size_t>(wrote);
        }
        if (EVP_DigestUpdate(writer->digest_.get(), bytes.data(), bytes.size()) != 1)
            return {writer->fail(crypto_failure())};
        writer->size_ += bytes.size();
        return {{}, std::move(writer)};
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
        if (auto error = writer->remove_owned(writer->pending_, writer->owns_pending_))
            return {writer->fail(system_failure(FileStage::remove_pending, error))};
        if (::fsync(writer->directory_.get()) != 0)
            return {writer->fail(system_failure(FileStage::sync_directory))};
        writer->owns_final_ = false;
        return {{}, std::move(ref)};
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
    Descriptor directory(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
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
