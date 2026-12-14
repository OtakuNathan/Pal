#include "package_transaction.hpp"
#include "package_storage.hpp"
#include "../persistence/io.hpp"
#include "../security/archive_redaction.hpp"
#include <chrono>
namespace pal::native_v1::config::packages {
namespace {
using ir::Json;
using persistence::Descriptor;
Failure cancelled() {
    return {"Package preparation cancelled", ECANCELED};
}
Preparation terminal(Outcome result) {
    if (auto* failure = std::get_if<Failure>(&result))
        return std::move(*failure);
    return std::get<Json>(std::move(result));
}
Outcome builtin(int dir, std::string root, std::string name, PreparePorts ports,
                std::stop_token stop) {
    if (!ports.builtin)
        return Failure{"Builtin distribution unavailable", ENOSYS};
    auto resolution = ports.builtin(name);
    if (auto* error = std::get_if<Failure>(&resolution))
        return std::move(*error);
    auto manifest = std::get<BuiltinManifest>(std::move(resolution));
    if (manifest.version.empty() || !ir::valid_utf8(manifest.version))
        return Failure{"Invalid builtin version"};
    if (manifest.module) {
        if (manifest.module->empty() || manifest.module->find('\0') != std::string::npos ||
            !ir::valid_utf8(*manifest.module))
            return Failure{"Invalid builtin installation module"};
        if (manifest.protocol != "pal.install.v1")
            return Failure{"Unsupported builtin installation protocol"};
        if (!ports.hook)
            return Failure{"Builtin installation hook unavailable", ENOSYS};
    }
    Json record = {
        {"kind", "builtin"}, {"id", name}, {"version", manifest.version}, {"status", "running"}};
    auto save = [&](std::string stage) -> std::optional<Failure> {
        record["stage"] = std::move(stage);
        record["updated_at"] =
            std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        if (ir::validate_wire_json(record))
            return Failure{"Invalid builtin installation record"};
        if (auto error = storage::publish(dir, "builtin-" + name + ".json", record.dump(), false)) {
            if (error->visible)
                error->failure.diagnostic += " (publication durability uncertain)";
            return std::move(error->failure);
        }
        return {};
    };
    auto failed = [&](std::string stage, Failure failure) -> Outcome {
        auto masked = security::redact_archive_text(std::move(failure.diagnostic));
        auto* message = std::get_if<std::string>(&masked);
        failure.diagnostic = message && !message->empty() && ir::valid_utf8(*message)
                                 ? std::move(*message)
                                 : "Builtin hook diagnostic unavailable";
        if (Json(failure.diagnostic).dump().size() > 8192)
            failure.diagnostic = stage + " failed: diagnostic exceeds journal capacity";
        record["status"] = "failed";
        record["error"] = failure.diagnostic;
        if (auto error = save(std::move(stage)))
            return Failure{failure.diagnostic + "; recording failure: " + error->diagnostic,
                           error->system};
        return failure;
    };
    for (std::string stage : {"check", "prepare", "verify"}) {
        if (stop.stop_requested())
            return failed(stage, cancelled());
        if (auto error = save(stage))
            return *error;
        Outcome receipt = manifest.module ? ports.hook({*manifest.module, stage, root, stop})
                                          : Outcome{Json{{"ok", true}, {"skipped", true}}};
        if (auto* error = std::get_if<Failure>(&receipt))
            return failed(stage, std::move(*error));
        auto result = std::get<Json>(std::move(receipt));
        if (!result.is_object() || !result.contains("ok") || !result["ok"].is_boolean() ||
            ir::validate_wire_json(result))
            return failed(stage, Failure{stage + " failed: invalid installation hook receipt"});
        if (result["ok"] == false)
            return failed(stage, Failure{stage + " failed: " + result.dump()});
        record[stage + "_result"] = std::move(result);
        // Leave space in the bounded journal for the job and a failure receipt.
        if (record.dump().size() > 1024 * 1024 - 16384) {
            record.erase(stage + "_result");
            return failed(
                stage,
                Failure{stage + " failed: installation receipt exceeds journal capacity", EFBIG});
        }
    }
    record["status"] = "ready";
    if (auto error = save("complete"))
        return *error;
    return record;
}
}
publication::Admission publication::acquire(std::string root, std::stop_token stop) {
    if (root.empty() || root.find('\0') != root.npos)
        return Failure{"Invalid runtime root", EINVAL};
    if (stop.stop_requested())
        return cancelled();
    Descriptor base(::open(root.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!base.valid())
        return Failure{"Package root unavailable", errno};
    auto packages = persistence::open_child(base.get(), "packages", true);
    if (!packages.failure.ok())
        return Failure{"Package directory unavailable", packages.failure.system};
    Descriptor lock(::openat(packages.value.get(), ".install.lock",
                             O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK,
                             0600));
    if (!lock.valid())
        return Failure{"Package lock unavailable", errno};
    struct stat info{};
    if (::fstat(lock.get(), &info))
        return Failure{"Package lock stat failed", errno};
    if (!S_ISREG(info.st_mode))
        return Failure{"Invalid package lock", EINVAL};
    if (::flock(lock.get(), LOCK_EX | LOCK_NB)) {
        if (errno == EWOULDBLOCK)
            return InstallBusy{};
        return Failure{"Package installation lock unavailable", errno};
    }
    auto records = persistence::open_child(packages.value.get(), "records", true);
    if (!records.failure.ok())
        return Failure{"Package records unavailable", records.failure.system};
    return Fence{std::move(lock), std::move(records.value)};
}
publication::Resolution publication::resolve(int dir, std::string root, job::Prepare request,
                                             PreparePorts ports, std::stop_token stop) {
    if (!package_id(request.name))
        return Failure{"Invalid package id", EINVAL};
    if (stop.stop_requested())
        return cancelled();
    if (request.kind != Kind::builtin) {
        bool plugin = request.kind == Kind::plugin;
        if (!plugin && request.kind != Kind::provider)
            return Failure{"Unknown package kind", EINVAL};
        auto prior =
            storage::read(dir, (plugin ? "plugin-" : "provider-") + request.name + ".json");
        if (auto* error = std::get_if<Failure>(&prior)) {
            if (error->system != ENOENT)
                return *error;
            if (!plugin)
                return Failure{"Package has no installation record", ENOENT};
        } else {
            auto record = std::get<Json>(std::move(prior));
            if (plugin && record.contains("status")) {
                auto status = record["status"];
                if (status == "uninstalling" || status == "cleanup_failed" ||
                    status == "uninstalled")
                    return Failure{
                        "Plugin is uninstalled or removal is incomplete; finish removal and use install_package"};
            }
            if (!record.contains("artifact") || !record["artifact"].is_string() ||
                record["artifact"] == "")
                return Failure{
                    "Legacy provider has no cached package artifact; reinstall its .whl with install_package"};
            if (!record.contains("sha256") || !record["sha256"].is_string())
                return Failure{"Invalid cached package digest"};
            return CachedArtifact{{request.kind, std::move(request.name)},
                                  std::move(root),
                                  record["artifact"].get<std::string>(),
                                  record["sha256"].get<std::string>(),
                                  stop};
        }
    }
    auto result = builtin(dir, std::move(root), std::move(request.name), std::move(ports), stop);
    if (auto* failure = std::get_if<Failure>(&result))
        return std::move(*failure);
    return std::get<Json>(std::move(result));
}
Preparation prepare(std::string root, job::Prepare request, PreparePorts ports,
                    std::stop_token stop) {
    auto gate = publication::acquire(root, stop);
    if (auto* failure = std::get_if<Failure>(&gate))
        return std::move(*failure);
    if (std::holds_alternative<InstallBusy>(gate))
        return InstallBusy{};
    auto reinstall = std::move(ports.reinstall);
    auto resolved =
        publication::resolve(std::get<publication::Fence>(gate).records.get(), std::move(root),
                             std::move(request), std::move(ports), stop);
    if (auto* failure = std::get_if<Failure>(&resolved))
        return std::move(*failure);
    if (auto* result = std::get_if<Json>(&resolved))
        return std::move(*result);
    if (!reinstall)
        return Failure{"Cached package installer unavailable", ENOSYS};
    if (stop.stop_requested())
        return cancelled();
    return terminal(reinstall(std::get<CachedArtifact>(std::move(resolved))));
}
}
