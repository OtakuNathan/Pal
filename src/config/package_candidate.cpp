#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/variant_access.hpp"
#include <utility>
#include <array>
#include "../include/pal_native/transfer.hpp"
#include "package_transaction.hpp"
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
Failure cancelled() {
    return {"Package preparation cancelled", ECANCELED};
}
Error target_admission(std::string root, Distribution host, Record identity, std::string target) {
    if (identity.kind == Kind::plugin) {
        for (auto conflict :
             std::array{host.source_root + "/pal/plugins_builtin/" + identity.id + "/plugin.toml",
                        root + "/plugins/_builtin/" + identity.id}) {
            struct stat st{};
            if (::lstat(conflict.c_str(), &st) == 0)
                return Failure{"Community package id conflicts with a built-in plugin", EEXIST};
            if (errno != ENOENT)
                return Failure{"Builtin identity unavailable", errno};
        }
    }
    struct stat st{};
    if (::lstat(target.c_str(), &st) == 0) {
        if (!S_ISDIR(st.st_mode))
            return Failure{"Package target must be a directory, not a symlink or file", EINVAL};
    } else if (errno != ENOENT)
        return Failure{"Package target unavailable", errno};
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
        auto* record = &candidate.record;
        wire_json::put(record, "stage", transfer::move(stage));
        wire_json::put(
            record, "updated_at",
            std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
                .count());
        if (ir::validate_wire_json(record))
            return Failure{"Invalid package receipt", EINVAL};
        if (auto failure = storage::publish(records.get(), filename, record->dump(), false))
            return (*transfer::move(failure)).failure;
        return {};
    }
    Failure failed(Failure failure, bool retain) {
        auto* record = &candidate.record;
        if (candidate.environment && !retain) {
            std::error_code ec;
            fs::remove_all(candidate.environment->root, ec);
            if (ec) {
                failure.diagnostic += "; candidate environment cleanup failed";
                failure.system = ec.value();
            }
        }
        auto masked = security::redact_archive_text(std::exchange(failure.diagnostic, {}));
        auto* reason = std::get_if<std::string>(&masked);
        failure.diagnostic.assign(reason && !reason->empty() && ir::valid_utf8(*reason)
                                      ? std::get<std::string>(transfer::move(masked))
                                      : "Package diagnostic unavailable");
        if (Json(failure.diagnostic).dump().size() > 8192)
            failure.diagnostic.assign("Package diagnostic exceeded journal limit");
        wire_json::put(record, "status", "failed");
        wire_json::put(record, "error", failure.diagnostic);
        if (auto error = save(record->value("stage", "check")))
            return Failure{failure.diagnostic + "; failure publication: " + error->diagnostic,
                           error->system};
        return failure;
    }
    Error stage(std::string name) {
        if (stop.stop_requested())
            return cancelled();
        if (auto failure = save(name))
            return failure;
        if (name == "install") {
            if (!wheel)
                return {};
            return install_wheel(distribution, *std::exchange(wheel, std::nullopt),
                                 *candidate.environment, stop);
        }
        auto result = [this, name]() -> Outcome {
            if (!hook)
                return Json{{"ok", true}, {"skipped", true}};
            auto operation = *hook;
            operation.stage.assign(name);
            if (name != "check" && candidate.environment)
                operation.environment.emplace(*candidate.environment);
            return file_hook(distribution, transfer::move(operation), stop);
        }();
        if (std::holds_alternative<Failure>(result))
            return std::get<Failure>(transfer::move(result));
        auto payload = std::get<Json>(transfer::move(result));
        if (!payload.is_object() || !payload.contains("ok") || payload["ok"] != true ||
            ir::validate_wire_json(&payload))
            return Failure{name + " failed: invalid installation hook receipt", EINVAL};
        if (name != "check") {
            auto key = name + "_result";
            wire_json::put(&candidate.record, key, transfer::move(payload));
            if (candidate.record.dump().size() > 1024 * 1024 - 16384) {
                candidate.record.erase(key);
                return Failure{name + " failed: receipt exceeds journal capacity", EFBIG};
            }
        }
        return {};
    }
    CandidateResult run() {
        if (wheel) {
            auto env = reserve_environment(distribution, wheel->identity, stop);
            if (std::holds_alternative<Failure>(env))
                return std::get<Failure>(transfer::move(env));
            candidate.environment.emplace(std::get<Environment>(transfer::move(env)));
            wire_json::put(&candidate.record, "environment", candidate.environment->root);
        }
        if (hook)
            wire_json::replace(
                &hook->context,
                {{"runtime_root", candidate.root},
                 {"package_dir", candidate.record["artifact"]},
                 {"target_dir", candidate.target},
                 {"python_executable",
                  candidate.environment ? candidate.environment->python() : distribution.python}});
        for (auto name : {"check", "install", "prepare", "verify"})
            if (auto error = stage(name))
                return failed(*transfer::move(error), false);
        if (stop.stop_requested())
            return failed(cancelled(), false);
        if (auto error = save("publish"))
            return failed(*transfer::move(error), false);
        return std::exchange(candidate, {});
    }
};
}
CandidateResult prepare_candidate(Distribution host, std::string root, artifact::Snapshot snapshot,
                                  std::stop_token stop) {
    if (stop.stop_requested())
        return cancelled();
    auto identity = snapshot.target;
    if (root.empty() || root.front() != '/' || root.find('\0') != root.npos ||
        !ir::valid_utf8(root) || !package_id(identity.id) ||
        (identity.kind != Kind::plugin && identity.kind != Kind::provider) ||
        host.source_root.empty() || host.source_root.front() != '/' || host.python.empty() ||
        host.python.front() != '/' || snapshot.sha256.size() != 64 ||
        snapshot.sha256.find_first_not_of("0123456789abcdef") != root.npos)
        return Failure{"Invalid candidate identity", EINVAL};
    bool plugin = identity.kind == Kind::plugin;
    std::string kind = plugin ? "plugin" : "provider";
    auto target = root + (plugin ? "/plugins/community/" : "/channel/providers/") + identity.id;
    if (auto error = target_admission(root, host, identity, target))
        return *transfer::move(error);
    Descriptor base(::pal::native_v1::posix::open_file(root.c_str(), O_DIRECTORY | O_CLOEXEC |
                                                                         O_RDONLY | O_NOFOLLOW));
    if (!base.valid())
        return Failure{"Package root unavailable", errno};
    auto packages = persistence::open_child(base.get(), "packages", true);
    if (!packages.failure.ok())
        return Failure{"Package directory unavailable", packages.failure.system};
    auto records = persistence::open_child(packages.value.get(), "records", true);
    if (!records.failure.ok())
        return Failure{"Package records unavailable", records.failure.system};
    auto filename = kind + "-" + identity.id + ".json";
    if (plugin) {
        auto prior = storage::read(records.value.get(), filename);
        if (auto* failure = std::get_if<Failure>(&prior)) {
            if (failure->system != ENOENT)
                return std::get<Failure>(transfer::move(prior));
        } else {
            auto* doc = &std::get<Json>(prior);
            if (doc->contains("status") &&
                ((*doc)["status"] == "uninstalling" || (*doc)["status"] == "cleanup_failed"))
                return Failure{"Plugin uninstall is incomplete; retry uninstall_plugin first",
                               EBUSY};
        }
    }
    Json record = {{"kind", kind},
                   {"id", identity.id},
                   {"version", snapshot.version},
                   {"status", "running"},
                   {"sha256", snapshot.sha256},
                   {"artifact", root + "/packages/artifacts/" + snapshot.sha256},
                   {"environment", nullptr}};
    Attempt attempt{transfer::move(host),
                    {root, transfer::move(target), identity, {}, transfer::move(record), {}},
                    transfer::move(records).value,
                    transfer::move(filename),
                    stop,
                    {},
                    {}};
    if (snapshot.wheel) {
        auto node = snapshot.files.extract(*snapshot.wheel);
        if (node.empty())
            return Failure{"Missing backend wheel", EINVAL};
        attempt.wheel.emplace(BackendWheel{{root, identity, snapshot.sha256, *snapshot.wheel},
                                           std::exchange(node.mapped(), {})});
    }
    if (snapshot.hooks) {
        auto node = snapshot.files.extract(*snapshot.hooks);
        if (node.empty())
            return Failure{"Missing package hook", EINVAL};
        attempt.hook.emplace(
            FileHook{*snapshot.hooks, std::exchange(node.mapped(), {}), {}, {}, {}});
    }
    for (auto it = snapshot.files.begin(); it != snapshot.files.end(); ++it)
        if (it->first.starts_with("host/"))
            attempt.candidate.host.emplace(it->first.substr(5), std::exchange(it->second, {}));
    return attempt.run();
}
}

namespace pal::native_v1::config::packages::publication {
namespace {
std::string filename(Record identity) {
    return (identity.kind == Kind::plugin ? "plugin-" : "provider-") + identity.id + ".json";
}
Failure reject(Candidate value, persistence::Descriptor records, Failure failure, bool retain) {
    auto name = filename(value.identity);
    Attempt attempt{
        {}, transfer::move(value), transfer::move(records), transfer::move(name), {}, {}, {}};
    return attempt.failed(transfer::move(failure), retain);
}
}
namespace {
Opened stage(Fence fence, std::string job, Candidate candidate, std::stop_token stop) {
    auto files = stage_files({transfer::move(job), candidate.root, candidate.identity,
                              std::exchange(candidate.host, {}), candidate.record},
                             stop);
    if (std::holds_alternative<Failure>(files))
        return reject(transfer::move(candidate), fence.records.take(),
                      std::get<Failure>(transfer::move(files)), false);
    return Transaction{transfer::move(fence), std::get<Files>(transfer::move(files)),
                       transfer::move(candidate)};
}
Opened legacy_provider(Fence fence, std::string root, std::string path, std::string job,
                       std::stop_token stop) {
    auto result = artifact::provider_wheel(transfer::move(path), stop);
    if (std::holds_alternative<Failure>(result))
        return std::get<Failure>(transfer::move(result));
    auto wheel = std::get<artifact::ProviderWheel>(transfer::move(result));
    Record identity{Kind::provider, wheel.id};
    ir::Json record = {{"kind", "provider"},     {"id", wheel.id},      {"version", wheel.version},
                       {"sha256", wheel.sha256}, {"status", "running"}, {"environment", nullptr}};
    Candidate value{root,
                    root + "/channel/providers/" + wheel.id,
                    identity,
                    transfer::move(wheel).host,
                    transfer::move(record),
                    {}};
    Attempt attempt{{}, transfer::move(value), fence.records.take(), filename(identity), stop, {},
                    {}};
    if (auto error = attempt.save("install"))
        return *transfer::move(error);
    fence.records.reset(attempt.records.take());
    return stage(transfer::move(fence), transfer::move(job), transfer::move(attempt).candidate,
                 stop);
}
}
Opened open(std::string root, Distribution distribution, job::Launch launch, std::stop_token stop) {
    if (!job_id(launch.id) || root.empty() || root.front() != '/')
        return Failure{"Invalid package submission", EINVAL};
    auto admission = acquire(root, stop);
    if (std::holds_alternative<Failure>(admission))
        return std::get<Failure>(transfer::move(admission));
    if (std::holds_alternative<InstallBusy>(admission))
        return InstallBusy{};
    auto fence = std::get<Fence>(transfer::move(admission));
    auto id = std::exchange(launch.id, {});
    artifact::Result snapshot;
    if (std::holds_alternative<job::Prepare>(launch.operation)) {
        auto result = resolve(fence.records.get(), root,
                              std::get<job::Prepare>(transfer::move(launch).operation),
                              distribution_ports(distribution), stop);
        if (std::holds_alternative<ir::Json>(result))
            return std::get<ir::Json>(transfer::move(result));
        if (std::holds_alternative<Failure>(result))
            return std::get<Failure>(transfer::move(result));
        transfer::install(&snapshot,
                          artifact::cached(std::get<CachedArtifact>(transfer::move(result))));
    } else if (auto* install = std::get_if<job::Install>(&launch.operation)) {
        auto path = std::exchange(install->path, {});
        if (path.starts_with("~/")) {
            auto* home = std::getenv("HOME");
            if (!home || *home != '/')
                return Failure{"Home directory unavailable", EINVAL};
            path.replace(0, 1, home);
        }
        if (path.ends_with(".whl"))
            return legacy_provider(transfer::move(fence), transfer::move(root),
                                   transfer::move(path), transfer::move(id), stop);
        if (!path.ends_with(".palpkg"))
            return Failure{"Expected a .palpkg or legacy provider .whl", EINVAL};
        transfer::install(&snapshot, artifact::admit(root, transfer::move(path), stop));
    } else
        return Failure{"Invalid publication operation", EINVAL};
    if (std::holds_alternative<Failure>(snapshot))
        return std::get<Failure>(transfer::move(snapshot));
    auto result = prepare_candidate(transfer::move(distribution), root,
                                    std::get<artifact::Snapshot>(transfer::move(snapshot)), stop);
    if (std::holds_alternative<Failure>(result))
        return std::get<Failure>(transfer::move(result));
    return stage(transfer::move(fence), transfer::move(id),
                 std::get<Candidate>(transfer::move(result)), stop);
}
Receipt Transaction::perform(Ticket ticket, Activation activation, std::stop_token stop) {
    if (ticket.job != files.job)
        return {ticket, Failure{"Foreign package effect", ESTALE}};
    if (ticket.effect == Effect::Publish && stop.stop_requested())
        return {ticket, cancelled()};
    if (ticket.effect != Effect::Record)
        return files.exchange(transfer::move(ticket));
    // Cancellation after publication cannot undo a confirmed activation.
    auto record = candidate.record;
    wire_json::put(&record, "activation",
                   activation == Activation::attached ? "attached" : "installed_inactive");
    wire_json::put(&record, "stage", "complete");
    wire_json::put(&record, "status", "ready");
    wire_json::put(
        &record, "updated_at",
        std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count());
    if (ir::validate_wire_json(&record))
        return {ticket, Failure{"Invalid final package receipt", EINVAL}};
    if (auto error = storage::publish(fence.records.get(), filename(candidate.identity),
                                      record.dump(), false)) {
        auto failure = std::exchange(error->failure, {});
        failure.diagnostic.assign(
            std::string(error->visible ? "Activated, final package record durability uncertain: "
                                       : "Activated, final package record unavailable: ") +
            failure.diagnostic);
        return {ticket, transfer::move(failure)};
    }
    wire_json::replace(&candidate.record, transfer::move(record));
    return {ticket, Success{}};
}
Outcome Transaction::finish(Closed closed) {
    if (closed.confirmed() && candidate.record.value("status", "") == "ready")
        return std::exchange(candidate.record, {});
    if (closed.issues.empty())
        return Failure{"Missing package publication receipt", EPROTO};
    auto failure = std::exchange(closed.issues.front().failure, {});
    for (size_t i = 1; i < closed.issues.size(); ++i)
        failure.diagnostic += "; " + closed.issues[i].failure.diagnostic;
    if (closed.activated)
        return failure;
    if (!closed.installed) {
        if (auto error = files.discard_candidate())
            failure.diagnostic += "; " + error->diagnostic;
    } else
        failure.diagnostic += "; installed files retained";
    return reject(std::exchange(candidate, {}), fence.records.take(), transfer::move(failure),
                  closed.installed);
}
}
