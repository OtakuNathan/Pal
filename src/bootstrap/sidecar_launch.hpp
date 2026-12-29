#pragma once
#include "../include/pal_native/transfer.hpp"
#include "plugin_child.hpp"
#include <filesystem>
#include <nlohmann/json.hpp>
#include <variant>
#include <set>

namespace pal::native_v1::bootstrap::sidecar_launch {
enum class Residency { resident, on_demand };
enum class Sandbox { off, platform };
#if defined(__APPLE__)
inline constexpr bool container_platform = true;
#else
inline constexpr bool container_platform = false;
#endif
inline bool pinned(std::string_view image) noexcept {
    auto at = image.find('@');
    auto name = image.substr(0, at);
    if (at != image.npos) {
        if (name.empty() || name.size() > 200 ||
            name.find_first_of("abcdefghijklmnopqrstuvwxyz0123456789") != 0 ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789./_:-") != name.npos)
            return false;
        image.remove_prefix(at + 1);
    }
    return image.starts_with("sha256:") && image.size() == 71 &&
           image.find_first_not_of("0123456789abcdef", 7) == image.npos;
}
struct Policy {
    Residency residency;
    Sandbox sandbox = Sandbox::off;
    unsigned idle_timeout_seconds = 300;
    std::string docker_image{};
};
enum class Failure {
    invalid_policy,
    continuous_service,
    unavailable,
    invalid_path,
    conflicting_mount,
    invalid_environment
};
using Configuration = std::variant<Policy, Failure>;
// Input comes from the host's per-plugin settings, never from a tool declaration.
inline Configuration configure(nlohmann::json settings, bool continuous, bool container) noexcept {
    if (!settings.is_object())
        return Failure::invalid_policy;
    Policy result{continuous ? Residency::resident : Residency::on_demand};
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        if (it.key() == "residency") {
            if (*it == "resident")
                result.residency = Residency::resident;
            else if (*it == "on_demand")
                result.residency = Residency::on_demand;
            else
                return Failure::invalid_policy;
        } else if (it.key() == "sandbox") {
            if (*it == "platform")
                result.sandbox = Sandbox::platform;
            else if (*it != "off")
                return Failure::invalid_policy;
        } else if (it.key() == "docker_image") {
            if (!container || !it->is_string() || !pinned(it->get_ref<std::string const&>()))
                return Failure::invalid_policy;
            result.docker_image.assign(it->get<std::string>());
        } else if (it.key() == "idle_timeout_seconds") {
            if (!it->is_number_integer() || *it < 1 || *it > 86400)
                return Failure::invalid_policy;
            result.idle_timeout_seconds = it->get<unsigned>();
        } else
            return Failure::invalid_policy;
    }
    if ((container && result.sandbox == Sandbox::platform) != !result.docker_image.empty())
        return Failure::invalid_policy;
    if (continuous && result.residency == Residency::on_demand)
        return Failure::continuous_service;
    return result;
}
inline Configuration configure(nlohmann::json settings, bool continuous) noexcept {
    return configure(transfer::move(settings), continuous, container_platform);
}

struct Mount {
    std::string source, target;
    bool writable{};
};
struct Grants {
    std::vector<Mount> mounts;
    bool network{};
    std::string interpreter{}, relay{};
};
using Plan = std::variant<plugin_child::Launch, Failure>;
inline bool canonical_source(std::string path) noexcept {
    if (path.empty() || path[0] != '/' || path.find('\0') != std::string::npos || path == "/")
        return false;
    std::error_code ec;
    auto value = std::filesystem::canonical(path, ec);
    return !ec && value.native() == path;
}
// The guest image supplies its own Linux SDK and interpreter. Mac host
// binaries, its venv and Docker credentials are never mounted in the guest.
inline Plan docker(plugin_child::Launch command, Policy policy, Grants grants) noexcept {
    if (!pinned(policy.docker_image) || command.private_fd < 0 || command.peer_fd < 0 ||
        !command.environment.empty() || grants.interpreter.empty() ||
        grants.interpreter.front() != '/' || !canonical_source(grants.relay))
        return Failure::invalid_policy;
    auto mounts = nlohmann::json::array();
    std::set<std::string> targets;
    for (auto mount = grants.mounts.cbegin(); mount != grants.mounts.cend(); ++mount) {
        if (!canonical_source(mount->source) ||
            mount->source.find_first_of(",\"\n\r") != std::string::npos)
            return Failure::invalid_path;
        if (!targets.insert(mount->target).second)
            return Failure::conflicting_mount;
        mounts.push_back({mount->source, mount->target, mount->writable});
    }
    command.arguments.insert(command.arguments.begin(), std::exchange(command.image, {}));
    auto plan = nlohmann::json{{"image", std::exchange(policy.docker_image, {})},
                               {"mounts", transfer::move(mounts)},
                               {"network", grants.network},
                               {"command", std::exchange(command.arguments, {})}};
    return plugin_child::Launch{std::exchange(grants.interpreter, {}),
                                {"-I", "-B", std::exchange(grants.relay, {}), "host", plan.dump()},
                                {},
                                command.private_fd,
                                true,
                                command.peer_fd};
}
// Mount targets are private to the plugin. System libraries are supplied
// read-only by the host. No inherited HOME, SSH agent or shell environment.
inline Plan local(plugin_child::Launch command, Policy policy, Grants grants) noexcept {
    if (policy.sandbox == Sandbox::off)
        return command;
#if defined(__APPLE__)
    return docker(transfer::move(command), transfer::move(policy), transfer::move(grants));
#elif defined(__linux__)
    if (!canonical_source("/usr/bin/bwrap"))
        return Failure::unavailable;
    if (command.image.empty() || command.image[0] != '/' || command.private_fd < 0)
        return Failure::invalid_path;
    if (!command.environment.empty())
        return Failure::invalid_environment;
    std::vector<std::string> args = {"--unshare-all", "--new-session", "--die-with-parent",
                                     "--clearenv",    "--cap-drop",    "ALL",
                                     "--ro-bind",     "/usr",          "/usr",
                                     "--ro-bind-try", "/lib",          "/lib",
                                     "--ro-bind-try", "/lib64",        "/lib64",
                                     "--ro-bind-try", "/bin",          "/bin",
                                     "--proc",        "/proc",         "--dev",
                                     "/dev",          "--tmpfs",       "/tmp",
                                     "--setenv",      "PATH",          "/usr/bin:/bin",
                                     "--setenv",      "HOME",          "/tmp",
                                     "--chdir",       "/tmp"};
    if (grants.network)
        args.push_back("--share-net");
    std::set<std::string> targets;
    for (auto mount = grants.mounts.cbegin(); mount != grants.mounts.cend(); ++mount) {
        if (!canonical_source(mount->source) || !mount->target.starts_with("/pal/") ||
            mount->target.size() == 5 ||
            mount->target.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.", 5) !=
                std::string::npos ||
            mount->target == "/pal/." || mount->target == "/pal/..")
            return Failure::invalid_path;
        if (!targets.insert(mount->target).second)
            return Failure::conflicting_mount;
        if (mount->target == "/pal/models")
            args.insert(args.end(), {"--setenv", "PAL_TASK_MODELS", mount->target});
        if (mount->target == "/pal/inbox")
            args.insert(args.end(), {"--setenv", "PAL_BACKGROUND_INBOX", mount->target});
        if (mount->target == "/pal/archive")
            args.insert(args.end(), {"--setenv", "PAL_SCHEDULED_ARCHIVE", mount->target});
        if (mount->target == "/pal/memory")
            args.insert(args.end(), {"--setenv", "PAL_MEMORY_STORE", mount->target});
        if (mount->target == "/pal/state")
            args.insert(args.end(), {"--setenv", "PAL_PLUGIN_STATE", mount->target});
        args.insert(args.end(),
                    {mount->writable ? "--bind" : "--ro-bind", mount->source, mount->target});
    }
    args.insert(args.end(), {"--", std::exchange(command.image, {})});
    args.insert(args.end(), std::make_move_iterator(command.arguments.begin()),
                std::make_move_iterator(command.arguments.end()));
    return plugin_child::Launch{
        "/usr/bin/bwrap", transfer::move(args), {}, command.private_fd, false, command.peer_fd};
#else
    return Failure::unavailable;
#endif
}
}
