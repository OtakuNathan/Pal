#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_retirement.hpp"
#include "package_files.hpp"
#include <dirent.h>
#include "../persistence/io.hpp"
#include <filesystem>
#include <cstdio>

namespace pal::native_v1::config::packages::artifact {
namespace {
using persistence::Descriptor;
using Error = std::optional<Failure>;
// Every directory is opened relative to the private staging root. The
// manifest and payload bytes are the same values that passed inspection.
Error write_entry(int parent, std::string_view name, std::string_view bytes) {
    if (!safe_path(name))
        return Failure{"Invalid package member path", EINVAL};
    Descriptor child;
    for (auto slash = name.find('/'); slash != name.npos; slash = name.find('/')) {
        auto node =
            persistence::open_child(parent, std::string(name.substr(0, slash)).c_str(), true);
        if (!node.failure.ok())
            return Failure{"Package directory staging failed", node.failure.system};
        child.reset(transfer::move(node).value);
        parent = child.get();
        name.remove_prefix(slash + 1);
    }
    Descriptor output(::pal::native_v1::posix::open_at(
        parent, std::string(name).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
        0600));
    if (!output.valid())
        return Failure{"Package entry staging failed", errno};
    if (!persistence::write_text(output.get(), bytes, 0) || ::fsync(output.get()))
        return Failure{"Package entry write failed", errno};
    if (int rc = output.close())
        return Failure{"Package entry close failed", rc};
    if (::fsync(parent))
        return Failure{"Package entry directory sync failed", errno};
    return {};
}
Error stage(int parent, std::string name, Snapshot const* value, std::stop_token stop) {
    Descriptor folder(::pal::native_v1::posix::open_at(
        parent, name.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW));
    if (!folder.valid())
        return Failure{"Package staging directory unavailable", errno};
    for (auto file = value->files.cbegin(); file != value->files.cend(); ++file) {
        if (stop.stop_requested())
            return Failure{"Package installation cancelled", ECANCELED};
        if (auto failure = write_entry(folder.get(), file->first, file->second))
            return failure;
    }
    if (int rc = folder.close())
        return Failure{"Package staging directory close failed", rc};
    return {};
}
int publish(int parent, std::string temporary, int destination, std::string target, bool replace) {
#if defined(__linux__)
    return ::renameat2(parent, temporary.c_str(), destination, target.c_str(),
                       replace ? RENAME_EXCHANGE : RENAME_NOREPLACE);
#elif defined(__APPLE__)
    return ::renameatx_np(parent, temporary.c_str(), destination, target.c_str(),
                          replace ? RENAME_SWAP : RENAME_EXCL);
#else
    errno = ENOTSUP;
    return -1;
#endif
}
}
Result admit(std::string root, std::string path, std::stop_token stop) {
    auto result = archive_file(transfer::move(path), stop);
    if (std::holds_alternative<Failure>(result))
        return result;
    auto* value = &std::get<Snapshot>(result);
    if (root.empty() || root.front() != '/' || root.find('\0') != root.npos)
        return Failure{"Invalid package root", EINVAL};
    while (root.size() > 1 && root.back() == '/')
        root.pop_back();
    Descriptor base(::pal::native_v1::posix::open_file(root.c_str(), O_RDONLY | O_CLOEXEC |
                                                                         O_NOFOLLOW | O_DIRECTORY));
    if (!base.valid())
        return Failure{"Package root unavailable", errno};
    auto packages = persistence::open_child(base.get(), "packages", true);
    if (!packages.failure.ok())
        return Failure{"Package directory unavailable", packages.failure.system};
    auto cache = persistence::open_child(packages.value.get(), "artifacts", true);
    if (!cache.failure.ok())
        return Failure{"Package cache unavailable", cache.failure.system};
    auto parent = cache.value.get();
    struct stat info{};
    bool replace = ::fstatat(parent, value->sha256.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0;
    if (!replace && errno != ENOENT)
        return Failure{"Package cache stat failed", errno};
    if (replace) {
        if (!S_ISDIR(info.st_mode))
            return Failure{"Invalid package cache directory", EINVAL};
        // Do not reuse a self-consistent but different manifest under this digest.
        auto prior = cached({value->target, root, root + "/packages/artifacts/" + value->sha256,
                             value->sha256, stop});
        if (auto* existing = std::get_if<Snapshot>(&prior);
            existing && existing->files == value->files)
            return result;
        if (auto* error = std::get_if<Failure>(&prior);
            error && error->system != EINVAL && error->system != ENOENT && error->system != EFBIG)
            return std::get<Failure>(transfer::move(prior));
    }
    auto token = persistence::random_hash();
    if (!token.failure.ok())
        return Failure{"Package staging name unavailable", EIO};
    auto name = ".unpack-" + persistence::hex(token.value);
    if (::mkdirat(parent, name.c_str(), 0700))
        return Failure{"Package cache staging failed", errno};
    auto error = stage(parent, name, value, stop);
    if (!error && stop.stop_requested())
        error.emplace(Failure{"Package installation cancelled", ECANCELED});
    if (!error && publish(parent, name, parent, value->sha256, replace))
        error.emplace(Failure{"Package cache publication failed", errno});
    bool visible = !error;
    if (visible && ::fsync(parent))
        error.emplace(Failure{"Package cache published but directory sync failed", errno});
    if (!visible || replace) {
        std::error_code ec;
        std::filesystem::remove_all(std::filesystem::path(root) / "packages" / "artifacts" / name,
                                    ec);
        if (ec)
            return Failure{(error ? error->diagnostic + "; " : "Package cache published; ") +
                               "staging cleanup failed",
                           ec.value()};
    }
    if (error)
        return *transfer::move(error);
    return result;
}
}

namespace pal::native_v1::config::packages::publication {
namespace {
using persistence::Descriptor;
using Error = std::optional<Failure>;
constexpr int directory = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY;
bool matches(int parent, std::string_view name, int pinned) {
    struct stat current{}, expected{};
    return !::fstatat(parent, std::string(name).c_str(), &current, AT_SYMLINK_NOFOLLOW) &&
           !::fstat(pinned, &expected) && current.st_dev == expected.st_dev &&
           current.st_ino == expected.st_ino;
}
int clear_directory(int fd, unsigned remaining) {
    if (!remaining)
        return ELOOP;
    int copy = ::pal::native_v1::posix::open_at(fd, ".", directory);
    if (copy < 0)
        return errno;
    auto* stream = ::fdopendir(copy);
    if (!stream) {
        int rc = errno;
        ::close(copy);
        return rc;
    }
    int rc = 0;
    while (!rc) {
        errno = 0;
        auto* entry = ::readdir(stream);
        if (!entry) {
            rc = errno;
            break;
        }
        std::string_view name(entry->d_name);
        if (name == "." || name == "..")
            continue;
        struct stat st{};
        if (::fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW)) {
            rc = errno;
            break;
        }
        bool folder = S_ISDIR(st.st_mode);
        if (folder) {
            Descriptor child(::pal::native_v1::posix::open_at(fd, entry->d_name, directory));
            if (!child.valid()) {
                rc = errno;
                break;
            }
            rc = clear_directory(child.get(), remaining - 1);
        }
        if (!rc && ::unlinkat(fd, entry->d_name, folder ? AT_REMOVEDIR : 0))
            rc = errno;
    }
    if (::closedir(stream) && !rc)
        rc = errno;
    return rc;
}
}
Error Files::discard_candidate() const {
    if (!matches(archive.get(), name, candidate.get()))
        return Failure{"Candidate changed before cleanup", ESTALE};
    if (int rc = clear_directory(candidate.get(), 256))
        return Failure{"Candidate cleanup failed", rc};
    if (::unlinkat(archive.get(), name.c_str(), AT_REMOVEDIR) || ::fsync(archive.get()))
        return Failure{"Candidate removal failed", errno};
    return {};
}
Receipt Files::exchange(Ticket ticket) const {
    if (ticket.job != job)
        return {ticket, Failure{"Foreign package publication", ESTALE}};
    bool reverse = ticket.effect == Effect::Revert;
    if (!reverse && ticket.effect != Effect::Publish)
        return {ticket, Failure{"Invalid package file action", EINVAL}};
    auto from = reverse ? destination.get() : archive.get(),
         to = reverse ? archive.get() : destination.get();
    auto source = reverse ? id : name, target = reverse ? name : id;
    if (!matches(from, source, candidate.get()) ||
        (prior.valid() && !matches(to, target, prior.get())))
        return {ticket, Failure{"Package generation changed", ESTALE}};
    if (artifact::publish(from, source, to, target, prior.valid()))
        return {ticket, Failure{"Package directory exchange failed", errno}};
    int error = ::fsync(to) ? errno : 0;
    if (::fsync(from) && !error)
        error = errno;
    if (error)
        return {ticket, AppliedError{{"Package directory exchanged but sync failed", error}}};
    return {ticket, Success{}};
}
Staged stage_files(Input value, std::stop_token stop) {
    auto id = value.identity.id;
    bool plugin = value.identity.kind == Kind::plugin;
    if (!job_id(value.job) || (!plugin && value.identity.kind != Kind::provider) ||
        !package_id(id) || value.root.empty() || value.root.front() != '/' ||
        value.root.find('\0') != value.root.npos || value.host.empty() || !value.record.is_object())
        return Failure{"Invalid publication input", EINVAL};
    ir::Json receipt = ir::Json::object();
    for (auto key : {"id", "kind", "version", "sha256", "environment"}) {
        if (!value.record.contains(key))
            return Failure{"Incomplete package receipt", EINVAL};
        wire_json::put(&receipt, key, value.record[key]);
    }
    auto kind = plugin ? "plugin" : "provider";
    if (receipt["kind"] != kind || receipt["id"] != id || ir::validate_wire_json(&receipt))
        return Failure{"Invalid package receipt", EINVAL};
    if (!value.host.emplace(".pal-package.json", receipt.dump(2) + "\n").second)
        return Failure{"Reserved package receipt", EINVAL};
    Descriptor base(::pal::native_v1::posix::open_file(value.root.c_str(), directory));
    if (!base.valid())
        return Failure{"Package root unavailable", errno};
    Files files;
    files.id.assign(id);
    files.job.assign(std::exchange(value.job, {}));
    auto descend = [root = base.get()](std::initializer_list<char const*> nodes) {
        auto fd = root;
        Descriptor parent;
        for (auto node : nodes) {
            auto child = persistence::open_child(fd, node, true);
            if (!child.failure.ok())
                return child;
            parent.reset(transfer::move(child).value);
            fd = parent.get();
        }
        return persistence::Outcome<Descriptor>{{}, transfer::move(parent)};
    };
    auto archive = descend({"packages", "previous", kind, id.c_str()});
    if (!archive.failure.ok())
        return Failure{"Package archive unavailable", archive.failure.system};
    files.archive.reset(transfer::move(archive).value);
    auto dest = plugin ? descend({"plugins", "community"}) : descend({"channel", "providers"});
    if (!dest.failure.ok())
        return Failure{"Package destination unavailable", dest.failure.system};
    files.destination.reset(transfer::move(dest).value);
    files.prior.reset(Descriptor(
        ::pal::native_v1::posix::open_at(files.destination.get(), id.c_str(), directory)));
    if (!files.prior.valid() && errno != ENOENT)
        return Failure{"Invalid package target", errno};
    auto token = persistence::random_hash();
    if (!token.failure.ok())
        return Failure{"Package staging name unavailable", EIO};
    files.name.assign(persistence::hex(token.value).substr(0, 32));
    int parent = files.archive.get();
    if (::mkdirat(parent, files.name.c_str(), 0700))
        return Failure{"Package staging failed", errno};
    files.candidate.reset(
        Descriptor(::pal::native_v1::posix::open_at(parent, files.name.c_str(), directory)));
    if (!files.candidate.valid()) {
        int rc = errno;
        if (::unlinkat(parent, files.name.c_str(), AT_REMOVEDIR))
            return Failure{"Cannot open or remove package staging directory", errno};
        return Failure{"Cannot open package staging directory", rc};
    }
    Error error;
    for (auto file = value.host.cbegin(); file != value.host.cend(); ++file) {
        if (stop.stop_requested()) {
            error.emplace(Failure{"Package staging cancelled", ECANCELED});
            break;
        }
        if (auto failed = artifact::write_entry(files.candidate.get(), file->first, file->second)) {
            error.emplace(*transfer::move(failed));
            break;
        }
    }
    if (!error && ::fsync(parent))
        error.emplace(Failure{"Package staging sync failed", errno});
    if (!error)
        return files;
    if (auto cleanup = files.discard_candidate())
        return Failure{error->diagnostic + "; " + cleanup->diagnostic, cleanup->system};
    return *transfer::move(error);
}
}

namespace pal::native_v1::config::packages::removal {
Error Transaction::retire() {
    if (!installed.valid()) {
        struct stat current{};
        if (community.valid() &&
            (::fstatat(community.get(), id.c_str(), &current, AT_SYMLINK_NOFOLLOW) == 0 ||
             errno != ENOENT))
            return Failure{"Plugin appeared during removal", ESTALE};
        return {};
    }
    if (!publication::matches(community.get(), id, installed.get()))
        return Failure{"Plugin directory changed before retirement", ESTALE};
    if (artifact::publish(community.get(), id, archive.get(), retired, false))
        return Failure{"Cannot retire plugin without replacing an existing generation", errno};
    int error = ::fsync(archive.get()) ? errno : 0;
    if (::fsync(community.get()) && !error)
        error = errno;
    if (error)
        return Failure{"Plugin retired but directory sync failed", error};
    return {};
}
Error Transaction::cleanup(std::string relative) {
    if (!artifact::safe_path(relative) ||
        !(relative.starts_with("data/") || relative == "packages/previous/plugin/" + id ||
          relative == "packages/environments/plugin/" + id))
        return Failure{"Invalid plugin cleanup target", EINVAL};
    int parent = base.get();
    persistence::Descriptor folder;
    for (auto slash = relative.find('/'); slash != relative.npos; slash = relative.find('/')) {
        auto child = persistence::open_child(parent, relative.substr(0, slash).c_str(), false);
        if (!child.failure.ok())
            return Failure{"Plugin cleanup ancestor unavailable", child.failure.system};
        if (!child.value.valid())
            return {};
        folder.reset(transfer::move(child).value);
        parent = folder.get();
        relative.erase(0, slash + 1);
    }
    struct stat st{};
    if (::fstatat(parent, relative.c_str(), &st, AT_SYMLINK_NOFOLLOW)) {
        if (errno == ENOENT)
            return {};
        return Failure{"Plugin cleanup target unavailable", errno};
    }
    bool dir = S_ISDIR(st.st_mode);
    if (!dir && !S_ISREG(st.st_mode))
        return Failure{"Unsafe plugin cleanup target", EINVAL};
    if (dir) {
        persistence::Descriptor target(
            ::pal::native_v1::posix::open_at(parent, relative.c_str(), publication::directory));
        if (!target.valid())
            return Failure{"Plugin cleanup directory unavailable", errno};
        if (auto rc = publication::clear_directory(target.get(), 256))
            return Failure{"Plugin data cleanup failed", rc};
        if (!publication::matches(parent, relative, target.get()))
            return Failure{"Plugin cleanup target changed", ESTALE};
    }
    if (::unlinkat(parent, relative.c_str(), dir ? AT_REMOVEDIR : 0) || ::fsync(parent))
        return Failure{"Plugin cleanup not confirmed", errno};
    return {};
}
}
