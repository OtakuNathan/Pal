#pragma once
#include "package_files.hpp"
#include "package_candidate.hpp"
namespace pal::native_v1::config::packages::publication {
struct Fence {
    persistence::Descriptor lock, records;
};
using Admission = std::variant<Fence, Failure, InstallBusy>;
[[nodiscard]] Admission acquire(std::string root, std::stop_token stop);
using Resolution = std::variant<ir::Json, Failure, CachedArtifact>;
[[nodiscard]] Resolution resolve(int records, std::string root, job::Prepare, PreparePorts,
                                 std::stop_token);
struct Membership {
    bool existed, attached;
    [[nodiscard]] bool attach_after_scan(bool enabled) const {
        return existed ? attached : enabled;
    }
};
enum class Activation { attached, installed_inactive };
// Move this single owner with the worker continuation. The lock outlives
// all candidate data, including the last durable package receipt.
struct Transaction {
    Fence fence;
    Files files;
    Candidate candidate;
    [[nodiscard]] Receipt perform(Ticket, Activation, std::stop_token);
    [[nodiscard]] Outcome finish(Closed);
};
using Opened = std::variant<ir::Json, Failure, InstallBusy, Transaction>;
[[nodiscard]] Opened open(std::string root, Distribution, job::Launch, std::stop_token = {});
}
