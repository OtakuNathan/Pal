#pragma once
#include "package_job.hpp"
#include <functional>
#include <stop_token>
namespace pal::native_v1::config::packages {
struct BuiltinManifest {
    std::string version;
    std::optional<std::string> module;
    std::string protocol;
};
struct DistributionRoot {
    std::string path;
};
using ManifestResult = std::variant<BuiltinManifest, Failure>;
[[nodiscard]] ManifestResult distribution_manifest(DistributionRoot source, std::string name);
struct HookRequest {
    std::string module, stage, root;
    std::stop_token stop;
};
struct CachedArtifact {
    Record target;
    std::string root, path, sha256;
    std::stop_token stop;
};
struct PreparePorts {
    // Resolve only from the installed distribution, never from a runtime plugin.
    std::function<ManifestResult(std::string)> builtin;
    std::function<Outcome(HookRequest)> hook;
    std::function<Outcome(CachedArtifact)> reinstall;
};
// Only contention before admission may be rescheduled. System codes from a
// hook or publication cannot establish that the operation was never started.
struct InstallBusy {};
using Preparation = std::variant<ir::Json, Failure, InstallBusy>;
// Worker side only. The caller owns cancellation through the final publication.
[[nodiscard]] Preparation prepare(std::string root, job::Prepare request, PreparePorts ports,
                                  std::stop_token stop);
[[nodiscard]] inline Preparation prepare(std::string root, job::Prepare request,
                                         PreparePorts ports) {
    return prepare(transfer::move(root), transfer::move(request), transfer::move(ports), {});
}

}
