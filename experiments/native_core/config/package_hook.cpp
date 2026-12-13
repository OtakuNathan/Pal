#include "package_hook.hpp"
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
    if(!file_error) posix_spawn_file_actions_destroy(&files);
    if(!attr_error) posix_spawnattr_destroy(&attributes);
  }
  int setup(std::string cwd, int output) {
    if(file_error) return file_error;
    if(attr_error) return attr_error;
    if(output <= 2) return EBADF;
    if(auto rc = posix_spawn_file_actions_addchdir_np(&files, cwd.c_str())) return rc;
    if(auto rc = posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0)) return rc;
    for(int fd : {1, 2})
      if(auto rc = posix_spawn_file_actions_adddup2(&files, output, fd)) return rc;
    short flags = POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#if defined(__APPLE__)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
    if(auto rc = posix_spawn_file_actions_addclosefrom_np(&files, 3)) return rc;
#endif
    sigset_t signals;
    sigemptyset(&signals);
    if(auto rc = posix_spawnattr_setsigmask(&attributes, &signals)) return rc;
    sigaddset(&signals, SIGPIPE);
    if(auto rc = posix_spawnattr_setsigdefault(&attributes, &signals)) return rc;
    return posix_spawnattr_setflags(&attributes, flags);
  }
};
// Only the worker reaps this child. Its pid cannot be reused between
// observing a live child and signalling the group it leads.
Failure terminate_and_reap(pid_t child, Failure reason) {
  if(::kill(-child, SIGKILL) && errno != ESRCH) {
    reason = {reason.diagnostic + "; hook group termination failed", errno};
    if(::kill(child, SIGKILL) && errno != ESRCH) reason = {reason.diagnostic + "; hook termination failed", errno};
  }
  // Do not release the installation lock or delete the workspace until
  // waitpid has accounted for the child, even on a signalling error.
  int status{};
  while(::waitpid(child, &status, 0) < 0)
    if(errno != EINTR) return Failure{reason.diagnostic + "; hook reap failed", errno};
  return reason;
}
std::variant<int, Failure> join(pid_t child, std::stop_token stop, unsigned timeout_ms) {
  auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
  Descriptor ready;
#if defined(__linux__) && defined(SYS_pidfd_open)
  ready = Descriptor(static_cast<int>(::syscall(SYS_pidfd_open, child, 0)));
#endif
  for(;;) {
    int status{};
    auto rc = ::waitpid(child, &status, WNOHANG);
    if(rc == child) return status;
    if(rc < 0) {
      if(errno == EINTR) continue;
      return Failure{"Hook process join failed", errno};
    }
    auto remaining = std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now()).count();
    if(stop.stop_requested()) return terminate_and_reap(child, {"Package preparation cancelled", ECANCELED});
    if(remaining <= 0) return terminate_and_reap(child, {"Installation hook timed out", ETIMEDOUT});
    // A pidfd wakes immediately on Linux. Portable waitpid fallback and
    // cooperative cancellation share a bounded stop-check interval.
    pollfd event{ready.get(), POLLIN, 0};
    int wait = static_cast<int>(std::min<decltype(remaining)>(remaining, 25));
    if(::poll(&event, 1, wait) < 0 && errno != EINTR) return terminate_and_reap(child, {"Hook exit observation failed", errno});
  }
}
std::string diagnostic(int fd) {
  struct stat info{};
  if(::fstat(fd, &info) || info.st_size < 0) return "hook output stat failed";
  auto size = std::min<off_t>(info.st_size, 6144);
  std::string tail(static_cast<std::size_t>(size), '\0');
  if(::pread(fd, tail.data(), tail.size(), info.st_size - size) != size) return "hook output read failed";
  if(!ir::valid_utf8(tail)) return "hook output is not UTF-8";
  return (info.st_size > size ? "[output tail] " : "") + tail;
}
Outcome invoke(Distribution distribution, HookRequest request, std::string cwd) {
  Descriptor dir(::open(cwd.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
  if(!dir.valid()) return Failure{"Hook directory open failed", errno};
  if(auto failed = storage::publish(dir.get(), "context.json", Json{{"runtime_root", request.root}}.dump(), true)) return failed->failure;
  Descriptor output(::openat(dir.get(), "output", O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
  if(!output.valid()) return Failure{"Hook output open failed", errno};
  if(::unlinkat(dir.get(), "output", 0)) return Failure{"Hook output unlink failed", errno};
  SpawnSettings spawn;
  if(auto rc = spawn.setup(cwd, output.get())) return Failure{"Hook process setup failed", rc};
  std::vector<std::string> args = {distribution.python,
                                   "-I",
                                   "-B",
                                   distribution.source_root + "/pal/packages/hook_runner.py",
                                   "--stage",
                                   request.stage,
                                   "--context",
                                   cwd + "/context.json",
                                   "--result",
                                   cwd + "/result.json",
                                   "--module",
                                   request.module,
                                   "--source-root",
                                   distribution.source_root};
  std::vector<char*> argv;
  for(auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
#if defined(__APPLE__)
  auto env = *_NSGetEnviron();
#else
  auto env = ::environ;
#endif
  if(request.stop.stop_requested()) return Failure{"Package preparation cancelled", ECANCELED};
  pid_t child{};
  if(auto rc = posix_spawn(&child, distribution.python.c_str(), &spawn.files, &spawn.attributes, argv.data(), env)) return Failure{"Hook launch failed", rc};
  auto joined = join(child, request.stop, distribution.timeout_ms);
  if(auto* failure = std::get_if<Failure>(&joined)) {
    auto detail = diagnostic(output.get());
    if(!detail.empty()) failure->diagnostic += ": " + detail;
    return std::move(*failure);
  }
  int status = std::get<int>(joined);
  auto result = storage::read(dir.get(), "result.json");
  if(WIFEXITED(status) && WEXITSTATUS(status) == 0) return result;
  auto reason = WIFSIGNALED(status) ? "signal " + std::to_string(WTERMSIG(status)) : "exit " + std::to_string(WEXITSTATUS(status));
  if(auto* error = std::get_if<Failure>(&result); error && error->system != ENOENT)
    return Failure{request.stage + " failed (" + reason + "): " + error->diagnostic + "; " + diagnostic(output.get()), error->system};
  auto* detail = std::get_if<Json>(&result);
  return Failure{request.stage + " failed (" + reason + "): " + (detail ? detail->dump() : diagnostic(output.get()))};
}
bool absolute(std::string_view path) { return !path.empty() && path.front() == '/' && path.find('\0') == path.npos && ir::valid_utf8(path); }
Outcome hook(Distribution distribution, HookRequest request) {
  if(!absolute(distribution.python) || !absolute(distribution.source_root) || !absolute(request.root) || request.module.empty() ||
     request.module.find('\0') != request.module.npos || (request.stage != "check" && request.stage != "prepare" && request.stage != "verify"))
    return Failure{"Invalid installation hook parameters", EINVAL};
  std::error_code ec;
  auto base = fs::temp_directory_path(ec);
  if(ec || !base.is_absolute()) return Failure{"Temporary directory unavailable", ec.value()};
  auto path = (base / "pal-install-hook-XXXXXX").string();
  if(!::mkdtemp(path.data())) return Failure{"Hook workspace unavailable", errno};
  auto result = invoke(std::move(distribution), std::move(request), path);
  fs::remove_all(path, ec);
  if(ec) {
    if(auto* failure = std::get_if<Failure>(&result)) return Failure{failure->diagnostic + "; hook cleanup failed", ec.value()};
    return Failure{"Hook cleanup failed", ec.value()};
  }
  return result;
}
}
PreparePorts distribution_ports(Distribution distribution) {
  if(!absolute(distribution.source_root) || !absolute(distribution.python)) return {};
  return {
      [root = DistributionRoot{distribution.source_root + "/pal/plugins_builtin"}](std::string name) { return distribution_manifest(root, std::move(name)); },
      [host = std::move(distribution)](HookRequest request) { return hook(host, std::move(request)); },
      [](CachedArtifact request) -> Outcome {
        auto checked = artifact::cached(std::move(request));
        if(auto* failure = std::get_if<Failure>(&checked)) return std::move(*failure);
        return Failure{"Cached package installer unavailable", ENOSYS};
      }};
}
}
