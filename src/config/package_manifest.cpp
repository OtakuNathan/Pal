#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "package_prepare.hpp"
#include "../persistence/io.hpp"
#include <toml++/toml.hpp>
#if TOML_EXCEPTIONS || defined(__EXCEPTIONS)
#error Installation manifest decoding requires explicit outcomes
#endif
namespace pal::native_v1::config::packages {
ManifestResult distribution_manifest(DistributionRoot source, std::string name) {
    using persistence::Descriptor;
    if (!package_id(name))
        return Failure{"Invalid package id", EINVAL};
    if (source.path.empty() || source.path.front() != '/' ||
        source.path.find('\0') != source.path.npos)
        return Failure{"Invalid builtin distribution root", EINVAL};
    constexpr int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    Descriptor root(::pal::native_v1::posix::open_file(source.path.c_str(), flags));
    if (!root.valid())
        return Failure{"Builtin distribution unavailable", errno};
    Descriptor folder(::pal::native_v1::posix::open_at(root.get(), name.c_str(), flags));
    if (!folder.valid())
        return Failure{"Unknown builtin package", errno};
    Descriptor file(::pal::native_v1::posix::open_at(
        folder.get(), "plugin.toml", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return Failure{"Builtin manifest unavailable", errno};
    struct stat info{};
    if (::fstat(file.get(), &info))
        return Failure{"Builtin manifest stat failed", errno};
    if (!S_ISREG(info.st_mode) || info.st_size <= 0 || info.st_size > 1024 * 1024)
        return Failure{"Invalid builtin manifest file", EINVAL};
    std::string bytes(static_cast<std::size_t>(info.st_size), '\0');
    if (!persistence::read_bytes(file.get(), std::as_writable_bytes(std::span(bytes))))
        return Failure{"Builtin manifest read failed", errno};
    if (int rc = file.close())
        return Failure{"Builtin manifest close failed", rc};
    auto parsed = toml::parse(std::string_view(bytes));
    if (!parsed)
        return Failure{"Invalid builtin manifest TOML", EINVAL};
    auto id = parsed.table()["plugin_id"].value<std::string>();
    auto version = parsed.table()["version"].value<std::string>();
    if (id != name || !version || version->empty())
        return Failure{"Invalid builtin package identity", EINVAL};
    BuiltinManifest result{*transfer::move(version), {}, {}};
    auto installation = parsed.table()["installation"];
    if (!installation)
        return result;
    if (!installation.is_table())
        return Failure{"Invalid builtin installation table", EINVAL};
    auto module = installation["entrypoint"];
    if (!module)
        return result;
    auto entry = module.value<std::string>();
    if (!entry || entry->empty())
        return Failure{"Invalid builtin installation module", EINVAL};
    result.module.emplace(*transfer::move(entry));
    result.protocol.assign(installation["protocol"].value_or(std::string{}));
    return result;
}
}
