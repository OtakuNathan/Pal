#pragma once
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/transfer.hpp"
#include "../persistence/io.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <variant>
#include <signal.h>
#include <sys/types.h>

namespace pal::native_v1::bootstrap {
// Passive offline configuration fence. No process is started, signalled,
// terminated, connected to or given execution authority by this check.
struct RoleGroupIdentity {
    pid_t group{};
    std::string birth;
};
enum class RoleQuiescence { stopped, live, unverified };
namespace role_quiescence_detail {
inline bool decimal(std::string_view value, std::uint64_t* out) noexcept {
    auto parsed = std::from_chars(value.data(), value.data() + value.size(), *out);
    return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size();
}
#if defined(__linux__)
struct ProcStat {
    pid_t group{};
    char state{};
    std::string start;
};
enum class ProcReadCode { missing, invalid };
using ProcRead = std::variant<std::string, ProcReadCode>;
inline ProcRead read_text(std::string path, std::size_t bound) {
    persistence::Descriptor file(::pal::native_v1::posix::open_file(
        path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file.valid())
        return errno == ENOENT || errno == ESRCH ? ProcReadCode::missing : ProcReadCode::invalid;
    std::string data;
    char buffer[4096];
    for (;;) {
        auto count = ::read(file.get(), buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 || static_cast<std::size_t>(count) > bound - data.size())
            return ProcReadCode::invalid;
        if (!count)
            break;
        data.append(buffer, static_cast<std::size_t>(count));
    }
    if (file.close())
        return ProcReadCode::invalid;
    return data;
}
inline std::optional<ProcStat> parse_stat(std::string_view value) {
    auto end = value.rfind(')');
    if (end == value.npos)
        return {};
    auto remainder = value.substr(end + 1);
    ProcStat result;
    // /proc/<pid>/stat fields 3, 5 and 22 follow the parenthesized name.
    for (unsigned index = 3; index <= 22; ++index) {
        auto begin = remainder.find_first_not_of(" \t\r\n");
        if (begin == remainder.npos)
            return {};
        remainder.remove_prefix(begin);
        auto stop = remainder.find_first_of(" \t\r\n");
        const auto field = remainder.substr(0, stop);
        if (index == 3) {
            if (field.size() != 1)
                return {};
            result.state = field.front();
        } else if (index == 5) {
            std::uint64_t group = 0;
            if (!decimal(field, &group) ||
                group > static_cast<std::uint64_t>(std::numeric_limits<pid_t>::max()))
                return {};
            result.group = static_cast<pid_t>(group);
        } else if (index == 22) {
            std::uint64_t start = 0;
            if (!decimal(field, &start))
                return {};
            result.start.assign(field);
        }
        remainder.remove_prefix(stop == remainder.npos ? remainder.size() : stop);
    }
    return result;
}
using ProcResult = std::variant<ProcStat, ProcReadCode>;
inline ProcResult stat(std::string id) {
    auto read = read_text("/proc/" + transfer::move(id) + "/stat", 8192);
    if (auto* error = std::get_if<ProcReadCode>(&read))
        return *error;
    auto parsed = parse_stat(std::get<std::string>(read));
    if (!parsed)
        return ProcReadCode::invalid;
    return *transfer::move(parsed);
}
inline bool active(ProcStat const* value) noexcept {
    return value->state != 'Z' && value->state != 'X';
}
inline std::optional<std::string> boot_identity() {
    auto read = read_text("/proc/sys/kernel/random/boot_id", 128);
    auto* value = std::get_if<std::string>(&read);
    if (!value)
        return {};
    while (!value->empty() && (value->back() == '\n' || value->back() == '\r'))
        value->pop_back();
    if (value->empty())
        return {};
    return std::get<std::string>(transfer::move(read));
}
inline bool boot_format(std::string_view value) noexcept {
    if (value.size() != 36)
        return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        auto c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-')
                return false;
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}
inline RoleQuiescence members(pid_t group) {
    auto* raw = ::opendir("/proc");
    if (!raw)
        return RoleQuiescence::unverified;
    auto directory = std::unique_ptr<DIR, decltype(&::closedir)>(raw, ::closedir);
    bool uncertain = false;
    for (;;) {
        errno = 0;
        auto* entry = ::readdir(raw);
        if (!entry) {
            uncertain |= errno != 0;
            break;
        }
        auto name = std::string_view(entry->d_name);
        if (name.empty() ||
            !std::ranges::all_of(name, [](unsigned char c) { return c >= '0' && c <= '9'; }))
            continue;
        auto value = stat(std::string(name));
        if (auto* found = std::get_if<ProcStat>(&value)) {
            if (found->group == group && active(found))
                return RoleQuiescence::live;
        } else
            uncertain |= std::get<ProcReadCode>(value) != ProcReadCode::missing;
    }
    return uncertain ? RoleQuiescence::unverified : RoleQuiescence::stopped;
}
#endif
}
inline RoleQuiescence observe_role_group(RoleGroupIdentity identity) {
    if (identity.group <= 0)
        return RoleQuiescence::unverified;
#if defined(__linux__)
    namespace d = role_quiescence_detail;
    auto boot = d::boot_identity();
    if (!boot || !d::boot_format(*boot))
        return RoleQuiescence::unverified;
    auto separator = identity.birth.find(':');
    auto recorded_boot = std::string_view(identity.birth).substr(0, separator);
    std::uint64_t recorded_start{};
    bool valid_birth =
        separator != identity.birth.npos && d::boot_format(recorded_boot) &&
        d::decimal(std::string_view(identity.birth).substr(separator + 1), &recorded_start);
    if (valid_birth && recorded_boot != *boot)
        return RoleQuiescence::stopped;
    // Numeric group reuse is not the recorded role's process identity.
    auto leader = d::stat(std::to_string(identity.group));
    if (auto* found = std::get_if<d::ProcStat>(&leader);
        found && found->group == identity.group && d::active(found)) {
        if (!valid_birth)
            return RoleQuiescence::unverified;
        return found->start == std::string_view(identity.birth).substr(separator + 1)
                   ? RoleQuiescence::live
                   : RoleQuiescence::stopped;
    }
    auto members = d::members(identity.group);
    if (members != RoleQuiescence::live)
        return members;
    // A leader may have appeared during the scan. Re-observe before claiming
    // the inherited group is the old identity.
    auto observed = d::stat(std::to_string(identity.group));
    if (auto* found = std::get_if<d::ProcStat>(&observed);
        found && found->group == identity.group && d::active(found)) {
        if (!valid_birth)
            return RoleQuiescence::unverified;
        if (found->start != std::string_view(identity.birth).substr(separator + 1))
            return RoleQuiescence::stopped;
    }
    return valid_birth ? RoleQuiescence::live : RoleQuiescence::unverified;
#else
    // POSIX signal zero has no delivery/effect; only absence is proven on
    // platforms without the Linux birth identity. Any existing group stays
    // unverified rather than being mistaken for a stopped role.
    if (::kill(-identity.group, 0) == 0 || errno == EPERM)
        return RoleQuiescence::unverified;
    return errno == ESRCH ? RoleQuiescence::stopped : RoleQuiescence::unverified;
#endif
}
inline RoleQuiescence observe_role_publications(std::filesystem::path root) {
    for (auto const* name : {"manager.sock", "manager.port"}) {
        std::error_code ec;
        auto status = std::filesystem::symlink_status(root / "data/bunshin" / name, ec);
        if (status.type() != std::filesystem::file_type::not_found)
            return RoleQuiescence::unverified;
        if (ec && ec != std::errc::no_such_file_or_directory)
            return RoleQuiescence::unverified;
    }
    return RoleQuiescence::stopped;
}
}
