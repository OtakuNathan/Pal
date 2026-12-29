#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "package_storage.hpp"
#include "package_inventory.hpp"
#include "../persistence/io.hpp"
#include "../security/archive_redaction.hpp"
#include "pal_native/json_values.hpp"
#include <algorithm>

namespace pal::native_v1::config::packages {
bool package_id(std::string_view id) noexcept {
    return !id.empty() && id.size() <= 128 && id.find_first_of("._-") != 0 &&
           id.find_first_not_of(
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == id.npos;
}
bool job_id(std::string_view value) noexcept {
    return value.size() == 32 && value.find_first_not_of("0123456789abcdef") == value.npos;
}
namespace {
using persistence::Descriptor;
using ir::Json;
constexpr std::size_t limit = 1024 * 1024;
constexpr int folder_flags = O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW;
std::string normalized(std::string_view key) {
    std::string result;
    for (char c : key) {
        if (c >= 'A' && c <= 'Z')
            result += static_cast<char>(c - 'A' + 'a');
        else if (c >= 'a' && c <= 'z')
            result += c;
    }
    return result;
}
bool project(Json* value) {
    if (value->is_string()) {
        auto masked = security::redact_archive_text(value->get<std::string>());
        if (!std::holds_alternative<std::string>(masked))
            return false;
        wire_json::replace(value, std::get<std::string>(transfer::move(masked)));
    } else if (value->is_object()) {
        std::vector<std::string> private_keys;
        for (auto it = value->begin(); it != value->end(); ++it) {
            auto key = normalized(it.key());
            if (key == "traceback" || key == "stack" || key == "stacktrace" ||
                key == "errordiagnostic" || key == "failureattempts") {
                private_keys.push_back(it.key());
                continue;
            }
            if (key == "password" || key == "passwd" || key == "accesstoken" ||
                key == "refreshtoken" || key == "authtoken" || key == "token" || key == "apikey" ||
                key == "secret" || key == "authorization" || key == "proxyauthorization")
                wire_json::replace(&*it, "[redacted]");
            else if (!project(&*it))
                return false;
        }
        for (auto key = private_keys.cbegin(); key != private_keys.cend(); ++key)
            value->erase(*key);
    } else if (value->is_array())
        for (auto item = value->begin(); item != value->end(); ++item)
            if (!project(&*item))
                return false;
    return true;
}
struct File {
    std::string name;
    timespec time{};
    struct Key {
        std::string_view name;
        timespec time;
    };
    Key key() const noexcept {
        return {name, time};
    }
};
using Files = std::vector<File>;
std::variant<Files, Failure> files(int directory, bool jobs, std::optional<std::string> exact) {
    Files rows;
    if (exact) {
        struct stat info{};
        if (::fstatat(directory, exact->c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0)
            rows.push_back({*transfer::move(exact)});
        else if (errno != ENOENT)
            return Failure{"package record lookup failed", errno};
        return rows;
    }
    int copy = ::pal::native_v1::posix::open_at(directory, ".", folder_flags);
    if (copy < 0)
        return Failure{"package directory open failed", errno};
    auto* stream = ::fdopendir(copy);
    if (!stream) {
        auto code = errno;
        ::close(copy);
        return Failure{"package directory stream unavailable", code};
    }
    int error = 0;
    for (;;) {
        errno = 0;
        auto* entry = ::readdir(stream);
        if (!entry) {
            error = errno;
            break;
        }
        std::string name = entry->d_name;
        if (!name.ends_with(".json"))
            continue;
        if (!ir::valid_utf8(name)) {
            error = EILSEQ;
            break;
        }
        struct stat info{};
        if (::fstatat(directory, name.c_str(), &info, AT_SYMLINK_NOFOLLOW)) {
            error = errno;
            break;
        }
#ifdef __APPLE__
        auto time = info.st_mtimespec;
#else
        auto time = info.st_mtim;
#endif
        rows.push_back({transfer::move(name), time});
    }
    if (::closedir(stream) && !error)
        error = errno;
    if (error)
        return Failure{"package directory enumeration failed", error};
    std::ranges::sort(
        rows,
        [jobs](File::Key a, File::Key b) {
            if (jobs && a.time.tv_sec != b.time.tv_sec)
                return a.time.tv_sec > b.time.tv_sec;
            if (jobs && a.time.tv_nsec != b.time.tv_nsec)
                return a.time.tv_nsec > b.time.tv_nsec;
            return a.name < b.name;
        },
        &File::key);
    if (jobs && rows.size() > 20)
        rows.resize(20);
    return rows;
}
}
Outcome storage::read(int directory, std::string name) {
    if (name.find('/') != name.npos || name.find('\0') != name.npos || !name.ends_with(".json"))
        return Failure{"invalid package record name", EINVAL};
    Descriptor file(::pal::native_v1::posix::open_at(
        directory, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return Failure{"package record open failed", errno};
    struct stat info{};
    if (::fstat(file.get(), &info))
        return Failure{"package record stat failed", errno};
    if (!S_ISREG(info.st_mode) || info.st_size < 0 || info.st_size > static_cast<off_t>(limit))
        return Failure{"expected a regular package record up to 1 MiB"};
    std::string bytes;
    bytes.reserve(static_cast<std::size_t>(info.st_size));
    char chunk[8192];
    for (;;) {
        auto n = ::read(file.get(), chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return Failure{"package record read failed", errno};
        if (!n)
            break;
        if (static_cast<std::size_t>(n) > limit - bytes.size())
            return Failure{"package record exceeds 1 MiB"};
        bytes.append(chunk, static_cast<std::size_t>(n));
    }
    if (int rc = file.close())
        return Failure{"package record close failed", rc};
    auto parsed = ir::parse_json(bytes);
    auto* value = std::get_if<Json>(&parsed);
    if (!value || !value->is_object() || ir::validate_wire_json(&*value))
        return Failure{"expected a JSON object in package record"};
    return std::get<Json>(transfer::move(parsed));
}
namespace {
Outcome read_record(int directory, std::string name) {
    auto raw = storage::read(directory, transfer::move(name));
    if (!std::holds_alternative<Json>(raw))
        return raw;
    return project_record(std::get<Json>(transfer::move(raw)));
}
}
Outcome project_record(ir::Json value) {
    if (!project(&value))
        return Failure{"package diagnostic redaction failed"};
    return value;
}
Outcome inspect(std::string root, std::variant<Record, Jobs> query,
                std::optional<std::string> active) {
    auto* jobs = std::get_if<Jobs>(&query);
    Json result = {{"items", Json::array()}, {"errors", Json::array()}};
    if (jobs)
        wire_json::put(&result, "jobs", Json::array());
    std::optional<std::string> exact;
    if (auto* target = std::get_if<Record>(&query)) {
        if (!package_id(target->id))
            return Failure{"invalid package name"};
        exact.emplace(std::string(target->kind == Kind::builtin    ? "builtin-"
                                  : target->kind == Kind::provider ? "provider-"
                                                                   : "plugin-") +
                      target->id + ".json");
    } else if (jobs->id && !job_id(*jobs->id))
        return Failure{"invalid job id"};
    Descriptor base(::pal::native_v1::posix::open_file(root.c_str(), folder_flags));
    if (!base.valid())
        return Failure{"runtime directory unavailable", errno};
    Descriptor packages(::pal::native_v1::posix::open_at(base.get(), "packages", folder_flags));
    if (!packages.valid()) {
        if (errno == ENOENT)
            return result;
        return Failure{"package directory unavailable", errno};
    }
    for (bool history : {false, true}) {
        if (history && !jobs)
            break;
        Descriptor directory(::pal::native_v1::posix::open_at(
            packages.get(), history ? "jobs" : "records", folder_flags));
        if (!directory.valid()) {
            if (errno == ENOENT)
                continue;
            return Failure{"package inventory unavailable", errno};
        }
        auto entries = files(directory.get(), history,
                             history && jobs->id ? std::optional{*jobs->id + ".json"} : exact);
        if (std::holds_alternative<Failure>(entries))
            return std::get<Failure>(transfer::move(entries));
        for (auto file : transfer::Drain{std::get<Files>(transfer::move(entries))}) {
            auto read = read_record(directory.get(), file.name);
            if (auto* error = std::get_if<Failure>(&read)) {
                if (history)
                    return std::get<Failure>(transfer::move(read));
                result["errors"].push_back({{"record", file.name},
                                            {"error", error->diagnostic},
                                            {"system", error->system}});
                continue;
            }
            auto item = std::get<Json>(transfer::move(read));
            if (history) {
                if (!item.contains("job_id") || !item["job_id"].is_string() ||
                    !item.contains("status") || !item["status"].is_string())
                    return Failure{"invalid package job record"};
                auto id = item["job_id"].get<std::string>();
                if (!job_id(id) || file.name != id + ".json")
                    return Failure{"package job identity mismatch"};
                if (item["status"] == "running" && active != id) {
                    wire_json::put(&item, "status", "interrupted");
                    wire_json::put(
                        &item, "next_step",
                        "Retry the same package operation, including its uninstall data option");
                }
            }
            result[history ? "jobs" : "items"].push_back(transfer::move(item));
        }
        if (int rc = directory.close())
            return Failure{"package inventory close failed", rc};
    }
    if (int rc = packages.close())
        return Failure{"package directory close failed", rc};
    if (int rc = base.close())
        return Failure{"runtime directory close failed", rc};
    return result;
}
}
