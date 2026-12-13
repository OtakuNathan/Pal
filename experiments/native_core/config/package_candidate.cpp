#include "package_candidate.hpp"
#include "package_storage.hpp"
#include "../persistence/io.hpp"
#include "../security/archive_redaction.hpp"
#include <chrono>
#include <filesystem>

namespace pal::native_v1::config::packages {
namespace {
using ir::Json;
using persistence::Descriptor;
namespace fs = std::filesystem;
using Error = std::optional<Failure>;
Failure cancelled() { return {"Package preparation cancelled", ECANCELED}; }
Error target_admission(std::string root, Distribution host, Record identity, std::string target) {
  if(identity.kind == Kind::plugin) {
    for(auto const& conflict : {host.source_root + "/pal/plugins_builtin/" + identity.id + "/plugin.toml", root + "/plugins/_builtin/" + identity.id}) {
      struct stat st{};
      if(::lstat(conflict.c_str(), &st) == 0) return Failure{"Community package id conflicts with a built-in plugin", EEXIST};
      if(errno != ENOENT) return Failure{"Builtin identity unavailable", errno};
    }
  }
  struct stat st{};
  if(::lstat(target.c_str(), &st) == 0) {
    if(!S_ISDIR(st.st_mode)) return Failure{"Package target must be a directory, not a symlink or file", EINVAL};
  } else if(errno != ENOENT) return Failure{"Package target unavailable", errno};
  return {};
}
struct Attempt {
  Distribution distribution;
  Candidate candidate;
  Descriptor records;
  std::string filename;
  std::stop_token stop;
  std::optional<BackendWheel> wheel;
  std::optional<FileHook> hook;

  Error save(std::string stage) {
    auto& record = candidate.record;
    record["stage"] = std::move(stage);
    record["updated_at"] = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    if(ir::validate_wire_json(record)) return Failure{"Invalid package receipt", EINVAL};
    if(auto failure = storage::publish(records.get(), filename, record.dump(), false)) return std::move(failure->failure);
    return {};
  }
  Failure failed(Failure failure) {
    auto& record = candidate.record;
    if(candidate.environment) {
      std::error_code ec;
      fs::remove_all(candidate.environment->root, ec);
      if(ec) failure = {failure.diagnostic + "; candidate environment cleanup failed", ec.value()};
    }
    auto masked = security::redact_archive_text(std::move(failure.diagnostic));
    auto* reason = std::get_if<std::string>(&masked);
    failure.diagnostic = reason && !reason->empty() && ir::valid_utf8(*reason) ? std::move(*reason) : "Package diagnostic unavailable";
    if(Json(failure.diagnostic).dump().size() > 8192) failure.diagnostic = "Package diagnostic exceeded journal limit";
    record["status"] = "failed";
    record["error"] = failure.diagnostic;
    if(auto error = save(record.value("stage", "check"))) return Failure{failure.diagnostic + "; failure publication: " + error->diagnostic, error->system};
    return failure;
  }
  Error stage(std::string name) {
    if(stop.stop_requested()) return cancelled();
    if(auto failure = save(name)) return failure;
    if(name == "install") {
      if(!wheel) return {};
      return install_wheel(distribution, std::move(*wheel), *candidate.environment, stop);
    }
    Outcome result = Json{{"ok", true}, {"skipped", true}};
    if(hook) {
      auto operation = *hook;
      operation.stage = name;
      if(name != "check") operation.environment = candidate.environment;
      result = file_hook(distribution, std::move(operation), stop);
    }
    if(auto* failure = std::get_if<Failure>(&result)) return std::move(*failure);
    auto payload = std::get<Json>(std::move(result));
    if(!payload.is_object() || !payload.contains("ok") || payload["ok"] != true || ir::validate_wire_json(payload))
      return Failure{name + " failed: invalid installation hook receipt", EINVAL};
    if(name != "check") {
      auto key = name + "_result";
      candidate.record[key] = std::move(payload);
      if(candidate.record.dump().size() > 1024 * 1024 - 16384) {
        candidate.record.erase(key);
        return Failure{name + " failed: receipt exceeds journal capacity", EFBIG};
      }
    }
    return {};
  }
  CandidateResult run() {
    if(wheel) {
      auto env = reserve_environment(distribution, wheel->identity, stop);
      if(auto* failure = std::get_if<Failure>(&env)) return std::move(*failure);
      candidate.environment = std::get<Environment>(std::move(env));
      candidate.record["environment"] = candidate.environment->root;
    }
    if(hook)
      hook->context = {{"runtime_root", candidate.root},
                       {"package_dir", candidate.record["artifact"]},
                       {"target_dir", candidate.target},
                       {"python_executable", candidate.environment ? candidate.environment->python() : distribution.python}};
    for(auto name : {"check", "install", "prepare", "verify"})
      if(auto error = stage(name)) return failed(std::move(*error));
    if(stop.stop_requested()) return failed(cancelled());
    if(auto error = save("publish")) return failed(std::move(*error));
    return std::move(candidate);
  }
};
}
CandidateResult prepare_candidate(Distribution host, std::string root, artifact::Snapshot snapshot, std::stop_token stop) {
  if(stop.stop_requested()) return cancelled();
  auto identity = snapshot.target;
  if(root.empty() || root.front() != '/' || root.find('\0') != root.npos || !ir::valid_utf8(root) || !package_id(identity.id) ||
     (identity.kind != Kind::plugin && identity.kind != Kind::provider) || host.source_root.empty() || host.source_root.front() != '/' || host.python.empty() ||
     host.python.front() != '/' || snapshot.sha256.size() != 64 || snapshot.sha256.find_first_not_of("0123456789abcdef") != root.npos)
    return Failure{"Invalid candidate identity", EINVAL};
  bool plugin = identity.kind == Kind::plugin;
  std::string kind = plugin ? "plugin" : "provider";
  auto target = root + (plugin ? "/plugins/community/" : "/channel/providers/") + identity.id;
  if(auto error = target_admission(root, host, identity, target)) return std::move(*error);
  Descriptor base(::open(root.c_str(), O_DIRECTORY | O_CLOEXEC | O_RDONLY | O_NOFOLLOW));
  if(!base.valid()) return Failure{"Package root unavailable", errno};
  auto packages = persistence::open_child(base.get(), "packages", true);
  if(!packages.failure.ok()) return Failure{"Package directory unavailable", packages.failure.system};
  auto records = persistence::open_child(packages.value.get(), "records", true);
  if(!records.failure.ok()) return Failure{"Package records unavailable", records.failure.system};
  auto filename = kind + "-" + identity.id + ".json";
  if(plugin) {
    auto prior = storage::read(records.value.get(), filename);
    if(auto* failure = std::get_if<Failure>(&prior)) {
      if(failure->system != ENOENT) return std::move(*failure);
    } else {
      auto& doc = std::get<Json>(prior);
      if(doc.contains("status") && (doc["status"] == "uninstalling" || doc["status"] == "cleanup_failed"))
        return Failure{"Plugin uninstall is incomplete; retry uninstall_plugin first", EBUSY};
    }
  }
  Json record = {{"kind", kind},          {"id", identity.id},         {"version", snapshot.version},
                 {"status", "running"},   {"sha256", snapshot.sha256}, {"artifact", root + "/packages/artifacts/" + snapshot.sha256},
                 {"environment", nullptr}};
  Attempt attempt{std::move(host), {root, std::move(target), identity, {}, std::move(record), {}}, std::move(records.value), std::move(filename), stop, {}, {}};
  if(snapshot.wheel) {
    auto node = snapshot.files.extract(*snapshot.wheel);
    if(node.empty()) return Failure{"Missing backend wheel", EINVAL};
    attempt.wheel.emplace(BackendWheel{{root, identity, snapshot.sha256, *snapshot.wheel}, std::move(node.mapped())});
  }
  if(snapshot.hooks) {
    auto node = snapshot.files.extract(*snapshot.hooks);
    if(node.empty()) return Failure{"Missing package hook", EINVAL};
    attempt.hook.emplace(FileHook{*snapshot.hooks, std::move(node.mapped()), {}, {}, {}});
  }
  for(auto& [path, bytes] : snapshot.files)
    if(path.starts_with("host/")) attempt.candidate.host.emplace(path.substr(5), std::move(bytes));
  return attempt.run();
}
}
