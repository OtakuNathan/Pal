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
bool project(Json& value) {
    if (value.is_string()) {
        auto masked = security::redact_archive_text(value.get<std::string>());
        if (!std::holds_alternative<std::string>(masked))
            return false;
        value = std::get<std::string>(std::move(masked));
    } else if (value.is_object()) {
        for (auto it = value.begin(); it != value.end();) {
            auto key = normalized(it.key());
            if (key == "traceback" || key == "stack" || key == "stacktrace" ||
                key == "errordiagnostic" || key == "failureattempts") {
                it = value.erase(it);
                continue;
            }
            if (key == "password" || key == "passwd" || key == "accesstoken" ||
                key == "refreshtoken" || key == "authtoken" || key == "token" || key == "apikey" ||
                key == "secret" || key == "authorization" || key == "proxyauthorization")
                *it = "[redacted]";
            else if (!project(*it))
                return false;
            ++it;
        }
    } else if (value.is_array())
        for (auto& item : value)
            if (!project(item))
                return false;
    return true;
}
struct File {
    std::string name;
    timespec time{};
};
using Files = std::vector<File>;
std::variant<Files, Failure> files(int directory, bool jobs, std::optional<std::string> exact) {
    Files rows;
    if (exact) {
        struct stat info{};
        if (::fstatat(directory, exact->c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0)
            rows.push_back({std::move(*exact)});
        else if (errno != ENOENT)
            return Failure{"package record lookup failed", errno};
        return rows;
    }
    int copy = ::openat(directory, ".", folder_flags);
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
        rows.push_back({std::move(name), time});
    }
    if (::closedir(stream) && !error)
        error = errno;
    if (error)
        return Failure{"package directory enumeration failed", error};
    std::ranges::sort(rows, [jobs](auto const& a, auto const& b) {
        if (jobs && a.time.tv_sec != b.time.tv_sec)
            return a.time.tv_sec > b.time.tv_sec;
        if (jobs && a.time.tv_nsec != b.time.tv_nsec)
            return a.time.tv_nsec > b.time.tv_nsec;
        return a.name < b.name;
    });
    if (jobs && rows.size() > 20)
        rows.resize(20);
    return rows;
}
}
Outcome storage::read(int directory, std::string name) {
    if (name.find('/') != name.npos || name.find('\0') != name.npos || !name.ends_with(".json"))
        return Failure{"invalid package record name", EINVAL};
    Descriptor file(
        ::openat(directory, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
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
    if (!value || !value->is_object() || ir::validate_wire_json(*value))
        return Failure{"expected a JSON object in package record"};
    return std::move(*value);
}
namespace {
Outcome read_record(int directory, std::string name) {
    auto raw = storage::read(directory, std::move(name));
    auto* value = std::get_if<Json>(&raw);
    if (!value)
        return raw;
    return project_record(std::move(*value));
}
}
Outcome project_record(ir::Json value) {
    if (!project(value))
        return Failure{"package diagnostic redaction failed"};
    return value;
}
Outcome inspect(std::string root, std::variant<Record, Jobs> query,
                std::optional<std::string> active) {
    auto* jobs = std::get_if<Jobs>(&query);
    Json result = {{"items", Json::array()}, {"errors", Json::array()}};
    if (jobs)
        result["jobs"] = Json::array();
    std::optional<std::string> exact;
    if (auto* target = std::get_if<Record>(&query)) {
        auto const& id = target->id;
        if (!package_id(id))
            return Failure{"invalid package name"};
        exact = std::string(target->kind == Kind::builtin    ? "builtin-"
                            : target->kind == Kind::provider ? "provider-"
                                                             : "plugin-") +
                id + ".json";
    } else if (jobs->id && !job_id(*jobs->id))
        return Failure{"invalid job id"};
    Descriptor base(::open(root.c_str(), folder_flags));
    if (!base.valid())
        return Failure{"runtime directory unavailable", errno};
    Descriptor packages(::openat(base.get(), "packages", folder_flags));
    if (!packages.valid()) {
        if (errno == ENOENT)
            return result;
        return Failure{"package directory unavailable", errno};
    }
    for (bool history : {false, true}) {
        if (history && !jobs)
            break;
        Descriptor directory(::openat(packages.get(), history ? "jobs" : "records", folder_flags));
        if (!directory.valid()) {
            if (errno == ENOENT)
                continue;
            return Failure{"package inventory unavailable", errno};
        }
        auto entries = files(directory.get(), history,
                             history && jobs->id ? std::optional{*jobs->id + ".json"} : exact);
        if (auto* error = std::get_if<Failure>(&entries))
            return std::move(*error);
        for (auto& file : std::get<Files>(entries)) {
            auto read = read_record(directory.get(), file.name);
            if (auto* error = std::get_if<Failure>(&read)) {
                if (history)
                    return std::move(*error);
                result["errors"].push_back({{"record", file.name},
                                            {"error", error->diagnostic},
                                            {"system", error->system}});
                continue;
            }
            auto item = std::get<Json>(std::move(read));
            if (history) {
                if (!item.contains("job_id") || !item["job_id"].is_string() ||
                    !item.contains("status") || !item["status"].is_string())
                    return Failure{"invalid package job record"};
                auto id = item["job_id"].get<std::string>();
                if (!job_id(id) || file.name != id + ".json")
                    return Failure{"package job identity mismatch"};
                if (item["status"] == "running" && active != id) {
                    item["status"] = "interrupted";
                    item["next_step"] =
                        "Retry the same package operation, including its uninstall data option";
                }
            }
            result[history ? "jobs" : "items"].push_back(std::move(item));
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
