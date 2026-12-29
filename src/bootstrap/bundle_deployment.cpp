#include "../include/pal_native/interop/posix/open/file.hpp"
#include "pal_native/interop/posix/symbol.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "bundle_deployment.hpp"
#include "pal_native/model_host_port.hpp"
#include "../persistence/io.hpp"
#include <array>
#include <filesystem>
#include <dlfcn.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace pal::native_v1::bootstrap {
namespace {
namespace m = model;
namespace p = persistence;
enum class Kind { shape, assembly, strategy };
struct Image {
    Kind kind;
    std::string_view identity, filename;
};
constexpr Image images[] = {
#include "native_bundle_images.inc"
};
constexpr std::uint64_t max_image = 1024ull * 1024 * 1024;

std::optional<std::filesystem::path> executable_location() {
    std::error_code ec;
#if defined(__linux__)
    auto path = std::filesystem::canonical("/proc/self/exe", ec);
#elif defined(__APPLE__)
    std::vector<char> bytes(4096);
    std::uint32_t count = static_cast<std::uint32_t>(bytes.size());
    if (_NSGetExecutablePath(bytes.data(), &count) != 0) {
        if (!count || count > 1024 * 1024)
            return {};
        bytes.resize(count);
        if (_NSGetExecutablePath(bytes.data(), &count) != 0)
            return {};
    }
    auto path = std::filesystem::canonical(bytes.data(), ec);
#else
    return {};
#endif
#if defined(__linux__) || defined(__APPLE__)
    if (ec || !path.is_absolute())
        return {};
    return path;
#endif
}
bool same_file(struct stat a, struct stat b) noexcept {
    if (a.st_dev != b.st_dev || a.st_ino != b.st_ino || a.st_size != b.st_size ||
        a.st_mode != b.st_mode)
        return false;
#ifdef __APPLE__
    return a.st_mtimespec.tv_sec == b.st_mtimespec.tv_sec &&
           a.st_mtimespec.tv_nsec == b.st_mtimespec.tv_nsec &&
           a.st_ctimespec.tv_sec == b.st_ctimespec.tv_sec &&
           a.st_ctimespec.tv_nsec == b.st_ctimespec.tv_nsec;
#else
    return a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
           a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
#endif
}
using ImageRead = std::variant<m::ColdImageArtifact, BundleFailure>;
ImageRead inspect_image(int directory, std::filesystem::path root, Image image) {
    auto name = std::string(image.filename);
    struct ImageFile {
        p::Descriptor fd;
        std::string identity;
        ImageRead fail(BundleCode code, int system) noexcept {
            return BundleFailure{code, system, std::exchange(identity, {}), fd.close()};
        }
        ImageRead fail(BundleCode code) noexcept {
            return fail(transfer::move(code), 0);
        }
    };
    ImageFile file{p::Descriptor(::pal::native_v1::posix::open_at(
                       directory, name.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW)),
                   std::string(image.identity)};
    if (!file.fd.valid())
        return file.fail(BundleCode::image_open, errno);
    struct stat before{};
    if (::fstat(file.fd.get(), &before))
        return file.fail(BundleCode::image_type, errno);
    if (!S_ISREG(before.st_mode))
        return file.fail(BundleCode::image_type);
    if (before.st_size <= 0 || static_cast<std::uint64_t>(before.st_size) > max_image)
        return file.fail(BundleCode::image_size);
    auto digest =
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1)
        return file.fail(BundleCode::image_hash);
    std::array<unsigned char, 64 * 1024> buffer;
    std::uint64_t total = 0;
    for (;;) {
        auto count = ::read(file.fd.get(), buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            return file.fail(BundleCode::image_hash, errno);
        if (!count)
            break;
        total += static_cast<std::uint64_t>(count);
        if (total > static_cast<std::uint64_t>(before.st_size))
            return file.fail(BundleCode::image_changed);
        if (EVP_DigestUpdate(digest.get(), buffer.data(), static_cast<std::size_t>(count)) != 1)
            return file.fail(BundleCode::image_hash);
    }
    p::Hash hash{};
    unsigned size = 0;
    if (EVP_DigestFinal_ex(digest.get(), hash.data(), &size) != 1 || size != hash.size())
        return file.fail(BundleCode::image_hash);
    struct stat after{}, named{};
    if (::fstat(file.fd.get(), &after) ||
        ::fstatat(directory, name.c_str(), &named, AT_SYMLINK_NOFOLLOW))
        return file.fail(BundleCode::image_changed, errno);
    if (total != static_cast<std::uint64_t>(before.st_size) || !same_file(before, after) ||
        !same_file(after, named))
        return file.fail(BundleCode::image_changed);
    if (auto code = file.fd.close())
        return file.fail(BundleCode::close, code);
    return m::ColdImageArtifact{transfer::move(file).identity, (root / name).string(),
                                "sha256:" + p::hex(hash)};
}
bool same_artifacts(std::vector<m::ColdImageArtifact> before,
                    std::vector<m::ColdImageArtifact> after) noexcept {
    if (before.size() != after.size())
        return false;
    for (std::size_t i = 0; i < before.size(); ++i)
        if (before[i].identity != after[i].identity || before[i].path != after[i].path ||
            before[i].revision != after[i].revision)
            return false;
    return true;
}
}

BundleDirectory native_bundle_directory() {
    auto executable = executable_location();
    if (!executable)
        return BundleFailure{BundleCode::executable_location};
    Dl_info location{};
    if (!interop::image_location(&m::settle_budget_count, &location) || !location.dli_fname)
        return BundleFailure{BundleCode::host_location};
    std::error_code ec;
    auto host = std::filesystem::canonical(location.dli_fname, ec);
    if (ec || !host.filename().string().starts_with("libpal_native_model_host") ||
        !std::filesystem::is_regular_file(host, ec) || ec)
        return BundleFailure{BundleCode::host_location, ec.value()};
    auto directory = host.parent_path();
    // Accept only the build adjacency or the component's installed layout,
    // not a cwd, environment or runtime database supplied image directory.
    auto build = executable->parent_path();
    if (directory != build) {
        auto installed = std::filesystem::canonical(build / ".." / "lib" / "pal-native", ec);
        if (ec || installed != directory)
            return BundleFailure{BundleCode::foreign_host, ec.value()};
    }
    return directory.string();
}

BundleRead read_native_bundle() {
    auto located = native_bundle_directory();
    if (std::holds_alternative<BundleFailure>(located))
        return std::get<BundleFailure>(transfer::move(located));
    auto directory = std::filesystem::path(std::get<std::string>(transfer::move(located)));
    p::Descriptor root(::pal::native_v1::posix::open_file(
        directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!root.valid())
        return BundleFailure{BundleCode::directory, errno};
    m::HostEndpointPolicyQuery query;
    query.declared_transport.emplace(m::ColdDeclaredTransport{"", false});
    for (std::size_t slot = 0; slot < std::size(images); ++slot) {
        auto image = images[slot];
        auto loaded = inspect_image(root.get(), directory, image);
        if (auto* failure = std::get_if<BundleFailure>(&loaded)) {
            failure->directory_cleanup = root.close();
            return std::get<BundleFailure>(transfer::move(loaded));
        }
        auto value = std::get<m::ColdImageArtifact>(transfer::move(loaded));
        switch (image.kind) {
        case Kind::shape:
            query.shapes.push_back(transfer::move(value));
            break;
        case Kind::assembly:
            query.assemblies.push_back(transfer::move(value));
            break;
        case Kind::strategy:
            query.strategies.push_back(transfer::move(value));
            break;
        }
    }
    if (auto code = root.close())
        return BundleFailure{BundleCode::close, code};
    return BundleInventory{transfer::move(query)};
}
bool same_bundle_images(m::HostEndpointPolicyQuery before,
                        m::HostEndpointPolicyQuery after) noexcept {
    return same_artifacts(std::exchange(before.shapes, {}), std::exchange(after.shapes, {})) &&
           same_artifacts(std::exchange(before.assemblies, {}),
                          std::exchange(after.assemblies, {})) &&
           same_artifacts(std::exchange(before.strategies, {}),
                          std::exchange(after.strategies, {}));
}
}
