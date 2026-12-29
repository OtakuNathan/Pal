#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_artifact.hpp"
#include "../persistence/io.hpp"
#include "pal_native/json_values.hpp"
#include <archive.h>
#include <archive_entry.h>
#include <toml++/toml.hpp>
#include <set>
#include <strings.h>
#include <locale.h>
#include <algorithm>
#include <ctime>
#include <memory>
#if TOML_EXCEPTIONS || defined(__EXCEPTIONS)
#error Package decoding requires explicit outcomes
#endif
namespace pal::native_v1::config::packages::artifact {
bool safe_path(std::string_view path) {
    if (path.empty() || path.find('\\') != path.npos || path.find('\0') != path.npos ||
        !ir::valid_utf8(path))
        return false;
    for (;;) {
        auto slash = path.find('/');
        auto part = path.substr(0, slash);
        if (part.empty() || part == "." || part == "..")
            return false;
        if (slash == path.npos)
            return true;
        path.remove_prefix(slash + 1);
    }
}
namespace {
using persistence::Descriptor;
using Error = std::optional<Failure>;
using Bytes = std::variant<std::string, Failure>;
constexpr std::size_t max_bytes = 256u * 1024 * 1024, max_members = 4096;
constexpr int dir_flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
constexpr int file_flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW;
Failure cancelled() {
    return {"Package preparation cancelled", ECANCELED};
}
Bytes digest(std::string_view data) {
    auto sum = persistence::sha256_text(data);
    if (!sum.failure.ok())
        return Failure{"Package digest unavailable", EIO};
    return persistence::hex(sum.value);
}
Bytes read_file(Descriptor fd, std::size_t limit, std::stop_token stop) {
    if (!fd.valid())
        return Failure{"Package file unavailable", errno};
    struct stat info{};
    if (::fstat(fd.get(), &info))
        return Failure{"Package file stat failed", errno};
    if (!S_ISREG(info.st_mode) || info.st_size < 0)
        return Failure{"Invalid package file", EINVAL};
    if (static_cast<std::uint64_t>(info.st_size) > limit)
        return Failure{"Package exceeds archive limits", EFBIG};
    std::string data(static_cast<std::size_t>(info.st_size), '\0');
    std::size_t pos = 0;
    while (pos < data.size()) {
        if (stop.stop_requested())
            return cancelled();
        auto count =
            ::read(fd.get(), data.data() + pos, std::min<std::size_t>(65536, data.size() - pos));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return Failure{"Package read failed", count < 0 ? errno : EIO};
        pos += static_cast<std::size_t>(count);
    }
    if (::fstat(fd.get(), &info))
        return Failure{"Package file stat failed", errno};
    if (static_cast<std::uint64_t>(info.st_size) != data.size())
        return Failure{"Package changed while being read", ESTALE};
    if (int rc = fd.close())
        return Failure{"Package file close failed", rc};
    return data;
}
struct Tree {
    Files files;
    std::size_t remaining = max_bytes, entries{};
    std::stop_token stop;
    Error read(Descriptor folder, std::string prefix, unsigned depth) {
        if (depth > 128)
            return Failure{"Package directory nesting limit", ELOOP};
        if (!folder.valid())
            return Failure{"Package directory unavailable", errno};
        int child = posix::duplicate_cloexec(folder.get(), 0);
        if (child < 0)
            return Failure{"Package directory unavailable", errno};
        DIR* stream = ::fdopendir(child);
        if (!stream) {
            int rc = errno;
            (void)::close(child);
            return Failure{"Package directory stream unavailable", rc};
        }
        Error error;
        while (!error) {
            if (stop.stop_requested()) {
                error.emplace(cancelled());
                break;
            }
            errno = 0;
            auto* entry = ::readdir(stream);
            if (!entry) {
                if (errno)
                    error.emplace(Failure{"Package directory read failed", errno});
                break;
            }
            std::string name(entry->d_name);
            if (name == "." || name == "..")
                continue;
            if (!safe_path(name) || ++entries > max_members) {
                error.emplace(Failure{"Invalid package directory entry", EINVAL});
                break;
            }
            struct stat info{};
            if (::fstatat(folder.get(), name.c_str(), &info, AT_SYMLINK_NOFOLLOW)) {
                error.emplace(Failure{"Package entry stat failed", errno});
                break;
            }
            if (S_ISDIR(info.st_mode)) {
                if (auto nested = read(Descriptor(::pal::native_v1::posix::open_at(
                                           folder.get(), name.c_str(), dir_flags)),
                                       prefix + name + "/", depth + 1))
                    error.emplace(*transfer::move(nested));
            } else if (S_ISREG(info.st_mode)) {
                auto result = read_file(Descriptor(::pal::native_v1::posix::open_at(
                                            folder.get(), name.c_str(), file_flags)),
                                        remaining, stop);
                if (std::holds_alternative<Failure>(result)) {
                    error.emplace(std::get<Failure>(transfer::move(result)));
                    break;
                }
                auto data = std::get<std::string>(transfer::move(result));
                remaining -= data.size();
                if (!files.emplace(prefix + name, transfer::move(data)).second)
                    error.emplace(Failure{"Duplicate archive paths", EINVAL});
            } else
                error.emplace(Failure{"Package entry must be a regular file or directory", EINVAL});
        }
        if (::closedir(stream) && !error)
            error.emplace(Failure{"Package directory close failed", errno});
        if (int rc = folder.close(); rc && !error)
            error.emplace(Failure{"Package folder close failed", rc});
        return error;
    }
};
using Reader = std::unique_ptr<archive, decltype(&archive_read_free)>;
// Only wheel metadata is retained from a nested ZIP. Drain all members to
// check sizes, decompression and CRC before returning a verified snapshot.
std::variant<Files, Failure> decode_zip(std::string_view bytes, bool wheel, std::stop_token stop,
                                        bool provider) {
    Reader reader(archive_read_new(), archive_read_free);
    if (!reader || archive_read_support_format_zip_seekable(reader.get()) != ARCHIVE_OK ||
        archive_read_open_memory(reader.get(), bytes.data(), bytes.size()) != ARCHIVE_OK)
        return Failure{"Invalid package ZIP", EINVAL};
    Files files;
    std::set<std::string> names;
    std::size_t remaining = provider ? max_bytes / 2 : max_bytes;
    std::array<char, 32768> block;
    for (;;) {
        if (stop.stop_requested())
            return cancelled();
        archive_entry* entry = nullptr;
        auto code = archive_read_next_header(reader.get(), &entry);
        if (code == ARCHIVE_EOF)
            break;
        if (code != ARCHIVE_OK || !entry || !archive_entry_pathname(entry))
            return Failure{"Invalid ZIP member", EINVAL};
        bool folder = archive_entry_filetype(entry) == AE_IFDIR;
        if ((!folder && archive_entry_filetype(entry) != AE_IFREG) ||
            archive_entry_symlink(entry) || archive_entry_hardlink(entry) ||
            archive_entry_is_encrypted(entry))
            return Failure{"Unsupported ZIP member", EINVAL};
        std::string name = archive_entry_pathname(entry);
        if (folder && name.ends_with('/'))
            name.pop_back();
        if (!safe_path(name))
            return Failure{"Invalid ZIP member path", EINVAL};
        if (!names.insert(name).second)
            return Failure{"Duplicate archive paths", EINVAL};
        auto size = archive_entry_size(entry);
        if (names.size() > max_members || size < 0 ||
            static_cast<std::uint64_t>(size) > remaining || (folder && size))
            return Failure{"Package exceeds archive limits", EFBIG};
        if (folder)
            continue;
        if (provider && files.size() >= 2048)
            return Failure{"Provider wheel contains too many files", EFBIG};
        bool keep = !wheel || name.ends_with(".dist-info/METADATA");
        std::string data;
        std::size_t left = static_cast<std::size_t>(size);
        remaining -= left;
        for (;;) {
            if (stop.stop_requested())
                return cancelled();
            auto n = archive_read_data(reader.get(), block.data(), block.size());
            if (n == 0)
                break;
            if (n < 0 || static_cast<std::uint64_t>(n) > left)
                return Failure{"Invalid ZIP payload", EINVAL};
            left -= static_cast<std::size_t>(n);
            if (keep)
                data.append(block.data(), static_cast<std::size_t>(n));
        }
        if (left)
            return Failure{"Incomplete ZIP payload", EIO};
        if (keep)
            files.emplace(transfer::move(name), transfer::move(data));
    }
    if (archive_read_close(reader.get()) != ARCHIVE_OK)
        return Failure{"Package ZIP close failed", EIO};
    return files;
}
// Libarchive converts ZIP filenames into LC_CTYPE. Never change the
// process locale or leave the worker with a different locale after a join.
std::variant<Files, Failure> unpack(std::string_view bytes, bool wheel, std::stop_token stop,
                                    bool provider) {
#ifdef __APPLE__
    constexpr auto encoding = "UTF-8";
#else
    constexpr auto encoding = "C.UTF-8";
#endif
    auto locale = ::newlocale(LC_CTYPE_MASK, encoding, nullptr);
    if (!locale)
        return Failure{"Package UTF-8 locale unavailable", errno};
    auto previous = ::uselocale(locale);
    if (!previous) {
        int rc = errno;
        ::freelocale(locale);
        return Failure{"Package UTF-8 locale selection failed", rc};
    }
    auto result = decode_zip(bytes, wheel, stop, provider);
    if (!::uselocale(previous))
        return Failure{"Package locale restoration failed", errno};
    ::freelocale(locale);
    return result;
}
Error validate_wheel(std::string_view data, std::string_view version, std::stop_token stop) {
    auto decoded = unpack(data, true, stop, false);
    if (std::holds_alternative<Failure>(decoded))
        return std::get<Failure>(transfer::move(decoded));
    auto files = std::get<Files>(transfer::move(decoded));
    if (files.size() != 1)
        return Failure{"Backend wheel must have one METADATA", EINVAL};
    std::string_view text = files.begin()->second;
    bool found = false;
    while (!text.empty()) {
        auto end = text.find('\n');
        auto line = text.substr(0, end);
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        if (line.empty())
            break;
        if (line.size() >= 8 && !::strncasecmp(line.data(), "Version:", 8)) {
            line.remove_prefix(8);
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
                line.remove_prefix(1);
            if (found || line != version)
                return Failure{"Backend wheel version differs from package version", EINVAL};
            found = true;
        }
        if (end == text.npos)
            break;
        text.remove_prefix(end + 1);
    }
    if (!found)
        return Failure{"Backend wheel version differs from package version", EINVAL};
    return {};
}
Error runtime(Snapshot const* snapshot) {
    bool plugin = snapshot->target.kind == Kind::plugin;
    auto file = snapshot->files.find(plugin ? "host/plugin.toml" : "host/provider.toml");
    if (file == snapshot->files.end())
        return Failure{"Missing runtime manifest", ENOENT};
    auto parsed = toml::parse(std::string_view(file->second));
    if (!parsed)
        return Failure{"Invalid runtime manifest TOML", EINVAL};
    auto const* table = &parsed.table();
    if ((*table)[plugin ? "plugin_id" : "provider_id"].value<std::string>() !=
            snapshot->target.id ||
        (*table)["version"].value<std::string>() != snapshot->version)
        return Failure{"Package and runtime manifest identity/version differ", EINVAL};
    if (plugin && (*table)["lifecycle_protocol"].value<std::string>() != "raii.v1")
        return Failure{"Packaged plugins must implement raii.v1", EINVAL};
    auto entry = (*table)["entrypoint"].value<std::string>();
    if (!entry || entry->empty())
        return Failure{"Runtime entrypoint is required", EINVAL};
    bool path = !plugin && entry->ends_with(".py");
    if (!path)
        std::ranges::replace(*entry, '.', '/');
    if (!safe_path(*entry))
        return Failure{"Invalid runtime entrypoint", EINVAL};
    auto base = "host/" + *entry;
    if (!snapshot->files.contains(path ? base : base + ".py") &&
        !(plugin && snapshot->files.contains(base + "/__init__.py")))
        return Failure{"Runtime entrypoint must exist inside host payload", EINVAL};
    return {};
}
Result inspect(Files files, std::string sha, std::optional<Record> expected, std::stop_token stop) {
    auto manifest = files.find("package.json");
    if (manifest == files.end())
        return Failure{"Missing package manifest", ENOENT};
    auto decoded = ir::parse_json(manifest->second);
    auto* doc = std::get_if<ir::Json>(&decoded);
    if (!doc || !doc->is_object() || ir::validate_wire_json(&*doc))
        return Failure{"Invalid package manifest", EINVAL};
    auto field = [doc](char const* key) {
        auto value = doc->find(key);
        return value != doc->end() && value->is_string() ? value->get<std::string>()
                                                         : std::string{};
    };
    auto kind = field("kind");
    if (field("protocol") != "pal.install.v1" || (kind != "plugin" && kind != "provider"))
        return Failure{"Unsupported package protocol or kind", EINVAL};
    Snapshot snapshot{{kind == "plugin" ? Kind::plugin : Kind::provider, field("id")},
                      field("version"),
                      transfer::move(sha),
                      {},
                      {},
                      {}};
    if (!package_id(snapshot.target.id))
        return Failure{"Invalid package id", EINVAL};
    if (expected && (expected->id != snapshot.target.id || expected->kind != snapshot.target.kind))
        return Failure{"Cached package identity differs from requested package", EINVAL};
    if (snapshot.version.empty())
        return Failure{"Package version is required", EINVAL};
    for (auto key : {"wheel", "hooks"}) {
        if (!doc->contains(key) || (*doc)[key].is_null())
            continue;
        auto name = field(key);
        if (!safe_path(name) || name.find('/') != name.npos || name == "package.json" ||
            !files.contains(name))
            return Failure{std::string("Invalid ") + key + " path", EINVAL};
        if (key == std::string_view("wheel"))
            snapshot.wheel.emplace(transfer::move(name));
        else
            snapshot.hooks.emplace(transfer::move(name));
    }
    auto mode = field("python");
    if (mode != "venv" && mode != "host")
        return Failure{"python must be venv or host", EINVAL};
    if (mode == "venv" && !snapshot.wheel)
        return Failure{"venv packages require a backend wheel", EINVAL};
    if (mode == "host" && snapshot.wheel)
        return Failure{"Backend wheels require an isolated venv", EINVAL};
    auto sums = doc->find("files");
    if (sums == doc->end() || !sums->is_object() || sums->size() != files.size() - 1)
        return Failure{"Package file checksums do not match", EINVAL};
    std::set<std::string_view> directories;
    for (auto file = files.cbegin(); file != files.cend(); ++file) {
        std::string_view name = file->first;
        if (stop.stop_requested())
            return cancelled();
        unsigned depth = 0;
        for (auto pos = name.find('/'); pos != name.npos; pos = name.find('/', pos + 1)) {
            auto parent = std::string_view(name).substr(0, pos);
            if (files.contains(parent))
                return Failure{"Conflicting package paths", EINVAL};
            directories.insert(parent);
            if (++depth > 128 || directories.size() + files.size() > max_members)
                return Failure{"Package exceeds archive limits", EFBIG};
        }
        if (name == "package.json")
            continue;
        auto sum = digest(file->second);
        if (std::holds_alternative<Failure>(sum))
            return std::get<Failure>(transfer::move(sum));
        auto stored = sums->find(file->first);
        if (stored == sums->end() || *stored != std::get<std::string>(sum))
            return Failure{"Package file checksums do not match", EINVAL};
    }
    snapshot.files.merge(files);
    if (auto error = runtime(&snapshot))
        return Failure{error->diagnostic, error->system};
    if (snapshot.wheel)
        if (auto error = validate_wheel(snapshot.files.find(*snapshot.wheel)->second,
                                        snapshot.version, stop))
            return *transfer::move(error);
    return snapshot;
}
}
Result cached(CachedArtifact request) {
    if (request.stop.stop_requested())
        return cancelled();
    if (request.sha256.size() != 64 ||
        request.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
        return Failure{"Invalid cached package digest", EINVAL};
    if (request.root.empty() || request.root.front() != '/' ||
        request.root.find('\0') != request.root.npos)
        return Failure{"Invalid package root", EINVAL};
    while (request.root.size() > 1 && request.root.back() == '/')
        request.root.pop_back();
    if (request.path != request.root + "/packages/artifacts/" + request.sha256)
        return Failure{"Cached package location mismatch", EINVAL};
    Descriptor folder(::pal::native_v1::posix::open_file(request.root.c_str(), dir_flags));
    if (!folder.valid())
        return Failure{"Package root unavailable", errno};
    for (auto name : {"packages", "artifacts", request.sha256.c_str()}) {
        Descriptor next(::pal::native_v1::posix::open_at(folder.get(), name, dir_flags));
        if (!next.valid())
            return Failure{"Cached package directory unavailable", errno};
        folder.reset(transfer::move(next));
    }
    Tree tree{{}, max_bytes, 0, request.stop};
    if (auto error = tree.read(transfer::move(folder), {}, 0))
        return *transfer::move(error);
    return inspect(transfer::move(tree).files, std::exchange(request.sha256, {}),
                   std::exchange(request.target, {}), request.stop);
}
Result archive_file(std::string path, std::stop_token stop) {
    if (stop.stop_requested())
        return cancelled();
    if (path.find('\0') != path.npos || !path.ends_with(".palpkg"))
        return Failure{"Expected a .palpkg", EINVAL};
    auto result =
        read_file(Descriptor(::pal::native_v1::posix::open_file(path.c_str(), file_flags)),
                  max_bytes + 16 * 1024 * 1024, stop);
    if (std::holds_alternative<Failure>(result))
        return std::get<Failure>(transfer::move(result));
    auto bytes = std::get<std::string>(transfer::move(result));
    auto sha = digest(bytes);
    if (std::holds_alternative<Failure>(sha))
        return std::get<Failure>(transfer::move(sha));
    auto decoded = unpack(bytes, false, stop, false);
    if (std::holds_alternative<Failure>(decoded))
        return std::get<Failure>(transfer::move(decoded));
    return inspect(std::get<Files>(transfer::move(decoded)),
                   std::get<std::string>(transfer::move(sha)), {}, stop);
}
}

namespace pal::native_v1::config::packages::artifact {
namespace {
std::string trim_value(std::string_view input) {
    auto start = input.find_first_not_of(" \t\r\n");
    if (start == input.npos)
        return {};
    return std::string(input.substr(start, input.find_last_not_of(" \t\r\n") - start + 1));
}
}
std::variant<ProviderWheel, Failure> provider_wheel(std::string path, std::stop_token stop) {
    if (stop.stop_requested())
        return cancelled();
    if (!path.ends_with(".whl") || path.find('\0') != path.npos || !ir::valid_utf8(path))
        return Failure{"Invalid provider wheel path", EINVAL};
    auto input = read_file(Descriptor(::pal::native_v1::posix::open_file(path.c_str(), file_flags)),
                           max_bytes + 16 * 1024 * 1024, stop);
    if (std::holds_alternative<Failure>(input))
        return std::get<Failure>(transfer::move(input));
    auto bytes = std::get<std::string>(transfer::move(input));
    auto sha = digest(bytes);
    if (std::holds_alternative<Failure>(sha))
        return std::get<Failure>(transfer::move(sha));
    auto decoded = unpack(bytes, false, stop, true);
    if (std::holds_alternative<Failure>(decoded))
        return std::get<Failure>(transfer::move(decoded));
    auto files = std::get<Files>(transfer::move(decoded));
    std::string manifest, metadata;
    for (auto file = files.cbegin(); file != files.cend(); ++file) {
        std::string_view name = file->first;
        if (name == "provider.toml" || name.ends_with("/provider.toml")) {
            if (!manifest.empty() || name == "provider.toml" ||
                name.ends_with(".dist-info/provider.toml"))
                return Failure{"Expected one provider payload manifest", EINVAL};
            manifest.assign(name);
        }
        if (name.ends_with(".dist-info/METADATA")) {
            if (!metadata.empty())
                return Failure{"Expected one provider wheel METADATA", EINVAL};
            metadata.assign(name);
        }
    }
    if (manifest.empty() || metadata.empty())
        return Failure{"Missing provider manifest or wheel metadata", EINVAL};
    auto prefix = manifest.substr(0, manifest.rfind('/') + 1);
    auto parsed = toml::parse(std::string_view(files.find(manifest)->second));
    if (!parsed)
        return Failure{"Invalid provider manifest TOML", EINVAL};
    auto field = [table = &parsed.table()](char const* key) {
        return trim_value((*table)[key].value<std::string>().value_or(""));
    };
    auto id = field("provider_id"), version = field("version"), entry = field("entrypoint");
    if (!package_id(id) || version.empty() || !safe_path(entry))
        return Failure{"Invalid provider wheel declaration", EINVAL};
    std::string distribution, release;
    std::string_view text = files.find(metadata)->second;
    while (!text.empty()) {
        auto end = text.find('\n');
        auto line = text.substr(0, end);
        if (line.empty() || line == "\r")
            break;
        if (line.size() >= 5 && !::strncasecmp(line.data(), "Name:", 5)) {
            if (!distribution.empty())
                return Failure{"Duplicate provider distribution", EINVAL};
            distribution.assign(trim_value(line.substr(5)));
        }
        if (line.size() >= 8 && !::strncasecmp(line.data(), "Version:", 8)) {
            if (!release.empty())
                return Failure{"Duplicate provider version", EINVAL};
            release.assign(trim_value(line.substr(8)));
        }
        if (end == text.npos)
            break;
        text.remove_prefix(end + 1);
    }
    if (distribution.empty() || !ir::valid_utf8(distribution) || release != version)
        return Failure{"Provider wheel metadata differs from manifest", EINVAL};
    ProviderWheel wheel{id, version, std::get<std::string>(transfer::move(sha)), {}};
    for (auto file = files.begin(); file != files.end(); ++file) {
        std::string_view name = file->first;
        if (!name.starts_with(prefix) || name.ends_with(".pyc") ||
            name.find("/__pycache__/") != name.npos)
            continue;
        wheel.host.emplace(file->first.substr(prefix.size()), std::exchange(file->second, {}));
    }
    if (!wheel.host.contains(entry))
        return Failure{"Missing provider wheel entrypoint", EINVAL};
    auto now = std::time(nullptr);
    std::tm utc{};
    char time[40]{};
    if (now == std::time_t(-1) || !gmtime_r(&now, &utc) ||
        !std::strftime(time, sizeof(time), "%Y-%m-%dT%H:%M:%S+00:00", &utc))
        return Failure{"Provider receipt time unavailable", EIO};
    ir::Json receipt = {{"schema_version", 1},
                        {"provider_id", id},
                        {"provider_version", version},
                        {"distribution", distribution},
                        {"distribution_version", release},
                        {"wheel_filename", path.substr(path.find_last_of('/') + 1)},
                        {"wheel_sha256", wheel.sha256},
                        {"installed_at", time}};
    if (ir::validate_wire_json(&receipt) ||
        !wheel.host.emplace(".pal-provider-install.json", receipt.dump(2) + "\n").second)
        return Failure{"Invalid provider wheel receipt", EINVAL};
    return wheel;
}
}
