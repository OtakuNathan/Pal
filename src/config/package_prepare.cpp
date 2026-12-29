#include "../include/pal_native/interop/posix/open/file.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
    if (std::holds_alternative<Failure>(result))
        return std::get<Failure>(transfer::move(result));
    return std::get<Json>(transfer::move(result));
}
struct BuiltinJournal {
    int dir;
    std::string name;
    Json record;
    std::optional<Failure> save(std::string stage) {
        wire_json::put(&record, "stage", transfer::move(stage));
        wire_json::put(
            &record, "updated_at",
            std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
                .count());
        if (ir::validate_wire_json(&record))
            return Failure{"Invalid builtin installation record"};
        if (auto error = storage::publish(dir, "builtin-" + name + ".json", record.dump(), false)) {
            if (error->visible)
                error->failure.diagnostic += " (publication durability uncertain)";
            return (*transfer::move(error)).failure;
        }
        return {};
    }
    Outcome failed(std::string stage, Failure failure) {
        auto masked = security::redact_archive_text(std::exchange(failure.diagnostic, {}));
        auto* message = std::get_if<std::string>(&masked);
        failure.diagnostic.assign(message && !message->empty() && ir::valid_utf8(*message)
                                      ? std::get<std::string>(transfer::move(masked))
                                      : "Builtin hook diagnostic unavailable");
        if (Json(failure.diagnostic).dump().size() > 8192)
            failure.diagnostic.assign(stage + " failed: diagnostic exceeds journal capacity");
        wire_json::put(&record, "status", "failed");
        wire_json::put(&record, "error", failure.diagnostic);
        if (auto error = save(transfer::move(stage)))
            return Failure{failure.diagnostic + "; recording failure: " + error->diagnostic,
                           error->system};
        return failure;
    }
};
Outcome builtin(int dir, std::string root, std::string name, PreparePorts ports,
                std::stop_token stop) {
    if (!ports.builtin)
        return Failure{"Builtin distribution unavailable", ENOSYS};
    auto resolution = ports.builtin(name);
    if (std::holds_alternative<Failure>(resolution))
        return std::get<Failure>(transfer::move(resolution));
    auto manifest = std::get<BuiltinManifest>(transfer::move(resolution));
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
    BuiltinJournal journal{dir, transfer::move(name), transfer::move(record)};
    for (std::string stage : {"check", "prepare", "verify"}) {
        if (stop.stop_requested())
            return journal.failed(stage, cancelled());
        if (auto error = journal.save(stage))
            return *transfer::move(error);
        Outcome receipt = manifest.module ? ports.hook({*manifest.module, stage, root, stop})
                                          : Outcome{Json{{"ok", true}, {"skipped", true}}};
        if (std::holds_alternative<Failure>(receipt))
            return journal.failed(stage, std::get<Failure>(transfer::move(receipt)));
        auto result = std::get<Json>(transfer::move(receipt));
        if (!result.is_object() || !result.contains("ok") || !result["ok"].is_boolean() ||
            ir::validate_wire_json(&result))
            return journal.failed(stage,
                                  Failure{stage + " failed: invalid installation hook receipt"});
        if (result["ok"] == false)
            return journal.failed(stage, Failure{stage + " failed: " + result.dump()});
        wire_json::put(&journal.record, stage + "_result", transfer::move(result));
        // Leave space in the bounded journal for the job and a failure receipt.
        if (journal.record.dump().size() > 1024 * 1024 - 16384) {
            journal.record.erase(stage + "_result");
            return journal.failed(
                stage,
                Failure{stage + " failed: installation receipt exceeds journal capacity", EFBIG});
        }
    }
    wire_json::put(&journal.record, "status", "ready");
    if (auto error = journal.save("complete"))
        return *transfer::move(error);
    return transfer::move(journal).record;
}
}
publication::Admission publication::acquire(std::string root, std::stop_token stop) {
    if (root.empty() || root.find('\0') != root.npos)
        return Failure{"Invalid runtime root", EINVAL};
    if (stop.stop_requested())
        return cancelled();
    Descriptor base(::pal::native_v1::posix::open_file(root.c_str(), O_DIRECTORY | O_RDONLY |
                                                                         O_CLOEXEC | O_NOFOLLOW));
    if (!base.valid())
        return Failure{"Package root unavailable", errno};
    auto packages = persistence::open_child(base.get(), "packages", true);
    if (!packages.failure.ok())
        return Failure{"Package directory unavailable", packages.failure.system};
    Descriptor lock(::pal::native_v1::posix::open_at(
        packages.value.get(), ".install.lock",
        O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600));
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
    return Fence{transfer::move(lock), transfer::move(records).value};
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
                return std::get<Failure>(transfer::move(prior));
            if (!plugin)
                return Failure{"Package has no installation record", ENOENT};
        } else {
            auto record = std::get<Json>(transfer::move(prior));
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
            return CachedArtifact{{request.kind, std::exchange(request.name, {})},
                                  transfer::move(root),
                                  record["artifact"].get<std::string>(),
                                  record["sha256"].get<std::string>(),
                                  stop};
        }
    }
    auto result = builtin(dir, transfer::move(root), transfer::move(request).name,
                          transfer::move(ports), stop);
    if (std::holds_alternative<Failure>(result))
        return std::get<Failure>(transfer::move(result));
    return std::get<Json>(transfer::move(result));
}
Preparation prepare(std::string root, job::Prepare request, PreparePorts ports,
                    std::stop_token stop) {
    auto gate = publication::acquire(root, stop);
    if (std::holds_alternative<Failure>(gate))
        return std::get<Failure>(transfer::move(gate));
    if (std::holds_alternative<InstallBusy>(gate))
        return InstallBusy{};
    auto reinstall = std::exchange(ports.reinstall, {});
    auto resolved =
        publication::resolve(std::get<publication::Fence>(gate).records.get(), transfer::move(root),
                             transfer::move(request), transfer::move(ports), stop);
    if (std::holds_alternative<Failure>(resolved))
        return std::get<Failure>(transfer::move(resolved));
    if (std::holds_alternative<Json>(resolved))
        return std::get<Json>(transfer::move(resolved));
    if (!reinstall)
        return Failure{"Cached package installer unavailable", ENOSYS};
    if (stop.stop_requested())
        return cancelled();
    return terminal(reinstall(std::get<CachedArtifact>(transfer::move(resolved))));
}
}
