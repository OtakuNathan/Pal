#include "../include/pal_native/interop/posix/open/pidfd.hpp"
#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "package_environment.hpp"
#include "../security/archive_redaction.hpp"
#include "package_artifact.hpp"
#include "package_storage.hpp"
#include "../persistence/io.hpp"
#include <chrono>
#include <csignal>
#include <filesystem>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__APPLE__)
#include <crt_externs.h>
#endif

namespace pal::native_v1::config::packages {
namespace {
using persistence::Descriptor;
using ir::Json;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
struct SpawnSettings {
    posix_spawn_file_actions_t files{};
    posix_spawnattr_t attributes{};
    int file_error = posix_spawn_file_actions_init(&files);
    int attr_error = posix_spawnattr_init(&attributes);
    SpawnSettings() = default;
    SpawnSettings(SpawnSettings const&) = delete;
    ~SpawnSettings() {
        if (!file_error)
            posix_spawn_file_actions_destroy(&files);
        if (!attr_error)
            posix_spawnattr_destroy(&attributes);
    }
    int setup(std::string cwd, int output) {
        if (file_error)
            return file_error;
        if (attr_error)
            return attr_error;
        if (output <= 2)
            return EBADF;
        if (auto rc = posix_spawn_file_actions_addchdir_np(&files, cwd.c_str()))
            return rc;
        if (auto rc = posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0))
            return rc;
        for (int fd : {1, 2})
            if (auto rc = posix_spawn_file_actions_adddup2(&files, output, fd))
                return rc;
        short flags = POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#if defined(__APPLE__)
        flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
        if (auto rc = posix_spawn_file_actions_addclosefrom_np(&files, 3))
            return rc;
#endif
        sigset_t signals;
        sigemptyset(&signals);
        if (auto rc = posix_spawnattr_setsigmask(&attributes, &signals))
            return rc;
        sigaddset(&signals, SIGPIPE);
        if (auto rc = posix_spawnattr_setsigdefault(&attributes, &signals))
            return rc;
        return posix_spawnattr_setflags(&attributes, flags);
    }
};
// Only the worker reaps this child. Its pid cannot be reused between
// observing a live child and signalling the group it leads.
Failure terminate_and_reap(pid_t child, Failure reason) {
    if (::kill(-child, SIGKILL) && errno != ESRCH) {
        reason.system = errno;
        reason.diagnostic.append("; hook group termination failed");
        if (::kill(child, SIGKILL) && errno != ESRCH) {
            reason.system = errno;
            reason.diagnostic.append("; hook termination failed");
        }
    }
    // Do not release the installation lock or delete the workspace until
    // waitpid has accounted for the child, even on a signalling error.
    int status{};
    while (::waitpid(child, &status, 0) < 0)
        if (errno != EINTR)
            return Failure{reason.diagnostic + "; hook reap failed", errno};
    return reason;
}
std::variant<int, Failure> join(pid_t child, std::stop_token stop, unsigned timeout_ms) {
    auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
    Descriptor ready;
#if defined(__linux__) && defined(SYS_pidfd_open)
    ready.reset(Descriptor(posix::pid_descriptor(child)));
#endif
    for (;;) {
        int status{};
        auto rc = ::waitpid(child, &status, WNOHANG);
        if (rc == child)
            return status;
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            return Failure{"Hook process join failed", errno};
        }
        auto remaining = std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now()).count();
        if (stop.stop_requested())
            return terminate_and_reap(child, {"Package preparation cancelled", ECANCELED});
        if (remaining <= 0)
            return terminate_and_reap(child, {"Installation hook timed out", ETIMEDOUT});
        // A pidfd wakes immediately on Linux. Portable waitpid fallback and
        // cooperative cancellation share a bounded stop-check interval.
        pollfd event{ready.get(), POLLIN, 0};
        int wait = static_cast<int>(std::min<decltype(remaining)>(remaining, 25));
        if (::poll(&event, 1, wait) < 0 && errno != EINTR)
            return terminate_and_reap(child, {"Hook exit observation failed", errno});
    }
}
std::string diagnostic(int fd) {
    struct stat info{};
    if (::fstat(fd, &info) || info.st_size < 0)
        return "hook output stat failed";
    auto size = std::min<off_t>(info.st_size, 6144);
    std::string tail(static_cast<std::size_t>(size), '\0');
    if (::pread(fd, tail.data(), tail.size(), info.st_size - size) != size)
        return "hook output read failed";
    if (!ir::valid_utf8(tail))
        return "hook output is not UTF-8";
    return (info.st_size > size ? "[output tail] " : "") + tail;
}
struct Child {
    std::vector<std::string> arguments;
    std::optional<Environment> environment;
    std::string stage;
    bool hook = false, pip = false;
};
std::vector<std::string> child_environment(Child const* child) {
#if defined(__APPLE__)
    auto env = *_NSGetEnviron();
#else
    auto env = ::environ;
#endif
    std::vector<std::string> values;
    std::string path;
    for (auto e = env; e && *e; ++e) {
        std::string_view item(*e);
        auto key = item.substr(0, item.find('='));
        if (key == "PYTHONPATH" || key == "PYTHONHOME" || key == "__PYVENV_LAUNCHER__" ||
            key == "PYTHONNOUSERSITE" || key == "PYTHONDONTWRITEBYTECODE" || key == "VIRTUAL_ENV")
            continue;
        if (child->environment && key == "PATH" && item.size() >= 5) {
            path.assign(item.substr(5));
            continue;
        }
        if (child->pip && key.starts_with("PIP_") && key != "PIP_INDEX_URL" &&
            key != "PIP_EXTRA_INDEX_URL" && key != "PIP_CERT" && key != "PIP_TRUSTED_HOST")
            continue;
        values.emplace_back(item);
    }
    if (child->environment) {
        values.push_back("VIRTUAL_ENV=" + child->environment->root);
        values.push_back("PATH=" + child->environment->root + "/bin" +
                         (path.empty() ? "" : ":" + path));
    }
    if (child->pip)
        values.emplace_back("PIP_CONFIG_FILE=/dev/null");
    values.emplace_back("PYTHONNOUSERSITE=1");
    values.emplace_back("PYTHONDONTWRITEBYTECODE=1");
    return values;
}
Outcome invoke(Child child_spec, std::string cwd, std::stop_token stop, unsigned timeout_ms) {
    Descriptor dir(::pal::native_v1::posix::open_file(cwd.c_str(), O_DIRECTORY | O_RDONLY |
                                                                       O_CLOEXEC | O_NOFOLLOW));
    if (!dir.valid())
        return Failure{"Child directory open failed", errno};
    Descriptor output(::pal::native_v1::posix::open_at(
        dir.get(), "output", O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!output.valid())
        return Failure{"Hook output open failed", errno};
    if (::unlinkat(dir.get(), "output", 0))
        return Failure{"Hook output unlink failed", errno};
    SpawnSettings spawn;
    if (auto rc = spawn.setup(cwd, output.get()))
        return Failure{"Hook process setup failed", rc};
    std::vector<char*> argv, env;
    for (auto arg = child_spec.arguments.begin(); arg != child_spec.arguments.end(); ++arg)
        argv.push_back(arg->data());
    argv.push_back(nullptr);
    auto values = child_environment(&child_spec);
    for (auto value = values.begin(); value != values.end(); ++value)
        env.push_back(value->data());
    env.push_back(nullptr);
    if (stop.stop_requested())
        return Failure{"Package preparation cancelled", ECANCELED};
    pid_t child{};
    if (auto rc = posix_spawn(&child, argv.front(), &spawn.files, &spawn.attributes, argv.data(),
                              env.data()))
        return Failure{"Hook launch failed", rc};
    auto joined = join(child, stop, timeout_ms);
    if (auto* failure = std::get_if<Failure>(&joined)) {
        auto detail = diagnostic(output.get());
        if (!detail.empty())
            failure->diagnostic += ": " + detail;
        return std::get<Failure>(transfer::move(joined));
    }
    int status = std::get<int>(joined);
    if (!child_spec.hook) {
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
            return Json(diagnostic(output.get()));
        auto reason = WIFSIGNALED(status) ? "signal " + std::to_string(WTERMSIG(status))
                                          : "exit " + std::to_string(WEXITSTATUS(status));
        auto detail = security::redact_archive_text(diagnostic(output.get()));
        auto* message = std::get_if<std::string>(&detail);
        return Failure{child_spec.stage + " failed (" + reason +
                       "): " + (message ? *message : "diagnostic unavailable")};
    }
    auto result = storage::read(dir.get(), "result.json");
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return result;
    auto reason = WIFSIGNALED(status) ? "signal " + std::to_string(WTERMSIG(status))
                                      : "exit " + std::to_string(WEXITSTATUS(status));
    if (auto* error = std::get_if<Failure>(&result); error && error->system != ENOENT)
        return Failure{child_spec.stage + " failed (" + reason + "): " + error->diagnostic + "; " +
                           diagnostic(output.get()),
                       error->system};
    auto* detail = std::get_if<Json>(&result);
    return Failure{child_spec.stage + " failed (" + reason +
                   "): " + (detail ? detail->dump() : diagnostic(output.get()))};
}
bool absolute(std::string_view path) {
    return !path.empty() && path.front() == '/' && path.find('\0') == path.npos &&
           ir::valid_utf8(path);
}
bool leaf(std::string_view name) {
    return !name.empty() && name != "." && name != ".." && name.find('/') == name.npos &&
           name.find('\\') == name.npos && name.find('\0') == name.npos && ir::valid_utf8(name);
}
std::optional<Failure> write_private(int parent, std::string name, std::string_view bytes) {
    Descriptor output(::pal::native_v1::posix::open_at(
        parent, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!output.valid())
        return Failure{"Package workspace file unavailable", errno};
    if (!persistence::write_text(output.get(), bytes, 0) || ::fsync(output.get()))
        return Failure{"Package workspace file write failed", errno};
    if (auto rc = output.close())
        return Failure{"Package workspace file close failed", rc};
    return {};
}
template <class Work, class... Args> Outcome workspace(Work work, Args... inputs) {
    std::error_code ec;
    auto base = fs::temp_directory_path(ec);
    if (ec || !base.is_absolute())
        return Failure{"Temporary directory unavailable", ec.value()};
    auto path = (base / "pal-install-hook-XXXXXX").string();
    if (!::mkdtemp(path.data()))
        return Failure{"Hook workspace unavailable", errno};
    auto result = work(path, transfer::move(inputs)...);
    fs::remove_all(path, ec);
    if (ec) {
        if (auto* failure = std::get_if<Failure>(&result))
            return Failure{failure->diagnostic + "; hook cleanup failed", ec.value()};
        return Failure{"Hook cleanup failed", ec.value()};
    }
    return result;
}
Outcome run_hook(Distribution distribution, std::variant<HookRequest, FileHook> operation,
                 std::stop_token stop) {
    if (stop.stop_requested())
        return Failure{"Package preparation cancelled", ECANCELED};
    if (!absolute(distribution.python) || !absolute(distribution.source_root))
        return Failure{"Invalid hook distribution", EINVAL};
    return workspace(
        [host = transfer::move(distribution),
         stop](std::string path, std::variant<HookRequest, FileHook> op) -> Outcome {
            Descriptor dir(::pal::native_v1::posix::open_file(
                path.c_str(), O_DIRECTORY | O_CLOEXEC | O_RDONLY | O_NOFOLLOW));
            if (!dir.valid())
                return Failure{"Hook workspace unavailable", errno};
            Json context;
            Child child;
            child.hook = true;
            if (auto* builtin = std::get_if<HookRequest>(&op)) {
                if (!absolute(builtin->root) || builtin->module.empty() ||
                    builtin->module.find('\0') != std::string::npos)
                    return Failure{"Invalid installation hook parameters", EINVAL};
                wire_json::replace(&context, {{"runtime_root", builtin->root}});
                child.stage.assign(builtin->stage);
            } else {
                auto* file = &std::get<FileHook>(op);
                if (!leaf(file->filename) || !file->context.is_object() ||
                    ir::validate_wire_json(&file->context))
                    return Failure{"Invalid file hook", EINVAL};
                if (auto error = write_private(dir.get(), file->filename, file->bytes))
                    return *transfer::move(error);
                wire_json::replace(&context, std::exchange(file->context, {}));
                child.stage.assign(std::exchange(file->stage, {}));
                if (file->environment)
                    child.environment.emplace(*std::exchange(file->environment, std::nullopt));
            }
            if (child.stage != "check" && child.stage != "prepare" && child.stage != "verify")
                return Failure{"Invalid hook stage", EINVAL};
            if (auto failed = storage::publish(dir.get(), "context.json", context.dump(), true))
                return failed->failure;
            child.arguments.assign({child.environment ? child.environment->python() : host.python,
                                    "-I", "-B", host.source_root + "/pal/packages/hook_runner.py",
                                    "--stage", child.stage, "--context", path + "/context.json",
                                    "--result", path + "/result.json"});
            if (auto* builtin = std::get_if<HookRequest>(&op))
                child.arguments.insert(child.arguments.end(), {"--module", builtin->module,
                                                               "--source-root", host.source_root});
            else
                child.arguments.insert(child.arguments.end(),
                                       {"--file", path + "/" + std::get<FileHook>(op).filename});
            return invoke(transfer::move(child), transfer::move(path), stop, host.timeout_ms);
        },
        transfer::move(operation));
}
}
Outcome file_hook(Distribution distribution, FileHook file, std::stop_token stop) {
    return run_hook(transfer::move(distribution), transfer::move(file), stop);
}
std::optional<Failure> install_wheel(Distribution host, BackendWheel wheel, Environment env,
                                     std::stop_token stop) {
    if (!absolute(env.root) || !absolute(host.python) || !leaf(wheel.identity.filename) ||
        !wheel.identity.filename.ends_with(".whl"))
        return Failure{"Invalid backend wheel destination", EINVAL};
    auto result = workspace([host = transfer::move(host), wheel = transfer::move(wheel), env,
                             stop](std::string path) -> Outcome {
        Descriptor dir(::pal::native_v1::posix::open_file(path.c_str(), O_DIRECTORY | O_CLOEXEC |
                                                                            O_RDONLY | O_NOFOLLOW));
        if (!dir.valid())
            return Failure{"Backend wheel workspace unavailable", errno};
        if (auto failure = write_private(dir.get(), wheel.identity.filename, wheel.bytes))
            return *transfer::move(failure);
        auto create =
            invoke({{host.python, "-I", "-B", "-m", "venv", env.root}, {}, "venv", false, true},
                   path, stop, host.timeout_ms);
        if (std::holds_alternative<Failure>(create))
            return create;
        auto install = invoke(
            {{env.python(), "-I", "-B", "-m", "pip", "install", "--disable-pip-version-check",
              "--no-input", path + "/" + wheel.identity.filename},
             env,
             "pip install",
             false,
             true},
            path, stop, host.timeout_ms);
        if (std::holds_alternative<Failure>(install))
            return install;
        auto check = invoke(
            {{env.python(), "-I", "-B", "-m", "pip", "check"}, env, "pip check", false, true}, path,
            stop, host.timeout_ms);
        if (std::holds_alternative<Failure>(check))
            return check;
        if (stop.stop_requested())
            return Failure{"Package preparation cancelled", ECANCELED};
        Descriptor root(::pal::native_v1::posix::open_file(
            env.root.c_str(), O_DIRECTORY | O_CLOEXEC | O_RDONLY | O_NOFOLLOW));
        if (!root.valid())
            return Failure{"Backend environment unavailable", errno};
        if (auto failure = write_private(root.get(), ".wheel-installed", wheel.identity.sha256))
            return *transfer::move(failure);
        if (::fsync(root.get()))
            return Failure{"Environment receipt sync failed", errno};
        return Json{{"ok", true}};
    });
    if (std::holds_alternative<Failure>(result))
        return std::get<Failure>(transfer::move(result));
    return {};
}
EnvironmentResult reserve_environment(Distribution host, BackendIdentity wheel,
                                      std::stop_token stop) {
    if (stop.stop_requested())
        return Failure{"Package preparation cancelled", ECANCELED};
    if (!absolute(host.python) || !absolute(wheel.root) || !package_id(wheel.target.id) ||
        (wheel.target.kind != Kind::plugin && wheel.target.kind != Kind::provider) ||
        !leaf(wheel.filename) || !wheel.filename.ends_with(".whl") || wheel.sha256.size() != 64 ||
        wheel.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
        return Failure{"Invalid backend wheel", EINVAL};
    auto version = workspace([host, stop](std::string path) {
        return invoke({{host.python, "-I", "-S", "--version"}, {}, "Interpreter version"},
                      transfer::move(path), stop, host.timeout_ms);
    });
    if (std::holds_alternative<Failure>(version))
        return std::get<Failure>(transfer::move(version));
    auto text = std::get<Json>(version).get<std::string>();
    if (!text.starts_with("Python 3."))
        return Failure{"Unsupported backend interpreter", EINVAL};
    auto end = text.find('.', 9);
    if (end == text.npos || end == 9 || text.find_first_not_of("0123456789", 9) != end)
        return Failure{"Invalid backend interpreter version", EINVAL};
    std::string name = wheel.sha256 + "-py" + text.substr(7, end - 7);
    Descriptor base(::pal::native_v1::posix::open_file(
        wheel.root.c_str(), O_DIRECTORY | O_CLOEXEC | O_RDONLY | O_NOFOLLOW));
    if (!base.valid())
        return Failure{"Backend root unavailable", errno};
    auto parent = wheel.root;
    for (auto component :
         {"packages", "environments", wheel.target.kind == Kind::plugin ? "plugin" : "provider",
          wheel.target.id.c_str()}) {
        auto next = persistence::open_child(base.get(), component, true);
        if (!next.failure.ok())
            return Failure{"Backend parent directory unavailable", next.failure.system};
        base.reset(transfer::move(next).value);
        parent += "/";
        parent += component;
    }
    // An existing generation may still have a live sidecar. Never reuse it,
    // even when both the artifact digest and the interpreter version match.
    if (::mkdirat(base.get(), name.c_str(), 0700)) {
        if (errno != EEXIST)
            return Failure{"Backend environment allocation failed", errno};
        auto token = persistence::random_hash();
        if (!token.failure.ok())
            return Failure{"Backend generation identity unavailable", EIO};
        name += "-" + persistence::hex(token.value).substr(0, 12);
        if (::mkdirat(base.get(), name.c_str(), 0700))
            return Failure{"Backend environment allocation failed", errno};
    }
    Environment env{parent + "/" + name};
    if (!::fsync(base.get()))
        return env;
    Failure error{"Backend environment directory sync failed", errno};
    std::error_code ec;
    fs::remove_all(env.root, ec);
    if (ec)
        return Failure{error.diagnostic + "; backend cleanup failed", ec.value()};
    return error;
}
PreparePorts distribution_ports(Distribution distribution) {
    if (!absolute(distribution.source_root) || !absolute(distribution.python))
        return {};
    return {[root = DistributionRoot{distribution.source_root + "/pal/plugins_builtin"}](
                std::string name) { return distribution_manifest(root, transfer::move(name)); },
            [host = transfer::move(distribution)](HookRequest request) {
                auto stop = request.stop;
                return run_hook(host, transfer::move(request), stop);
            },
            [](CachedArtifact request) -> Outcome {
                auto checked = artifact::cached(transfer::move(request));
                if (std::holds_alternative<Failure>(checked))
                    return std::get<Failure>(transfer::move(checked));
                return Failure{"Cached package installer unavailable", ENOSYS};
            }};
}
}
