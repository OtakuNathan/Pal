#include "../include/pal_native/transfer.hpp"
#include "package_removal_flow.hpp"
#include "package_activation.hpp"
#include "package_publication.hpp"
#include "plugin_inventory_work.hpp"
#include "package_job_work.hpp"
#include "loop_work_flow.hpp"
namespace pal::native_v1::bootstrap::plugin_inventory_work {
using loop_work::run;
namespace {
struct Inventory {
    using Result = InstalledRegistryObservation;
    std::string root;
    Result apply() {
        return observe_installed_plugin_registry(std::exchange(root, {}));
    }
};
struct ReadJobs {
    using Result = config::packages::Outcome;
    std::string root;
    config::packages::Jobs query;
    std::optional<std::string> active;
    Result apply() {
        return config::packages::inspect(std::exchange(root, {}), std::exchange(query, {}),
                                         std::exchange(active, {}));
    }
};
struct Persist {
    using Result = config::packages::job::Stored;
    std::string root;
    config::packages::job::Write request;
    Result apply() {
        return config::packages::job::persist(std::exchange(root, {}), std::exchange(request, {}));
    }
};
}
Enqueue submit(QueuePort loop, Port<InstalledRegistryObservation> port, std::string root,
               Done done) noexcept {
    if (!done || root.empty())
        return Enqueue::invalid;
    return run<Inventory>(
        {transfer::move(loop), {transfer::move(root)}}, transfer::move(port),
        [done = transfer::move(done)](std::variant<InstalledRegistryObservation, int> result) {
            if (auto* error = std::get_if<int>(&result))
                done(InstalledLanguageFailure{InstalledLanguageStage::work, 0, *error});
            else
                done(std::get<InstalledRegistryObservation>(transfer::move(result)));
        });
}
Enqueue submit_prepare(QueuePort loop, Port<packages::Preparation> port, PrepareWork work,
                       PrepareDone done) noexcept {
    if (!done || work.root.empty() || work.distribution.python.empty() ||
        work.distribution.source_root.empty())
        return Enqueue::invalid;
    return run<PrepareWork>(
        {transfer::move(loop), transfer::move(work)}, transfer::move(port),
        [done = transfer::move(done)](std::variant<packages::Preparation, int> result) {
            if (auto* error = std::get_if<int>(&result))
                done(packages::Failure{"package preparation submission failed", *error});
            else
                done(std::get<packages::Preparation>(transfer::move(result)));
        });
}
Enqueue submit_read(QueuePort loop, Port<packages::Outcome> port, std::string root,
                    packages::Jobs query, std::optional<std::string> active,
                    ReadDone done) noexcept {
    if (!done || root.empty())
        return Enqueue::invalid;
    return run<ReadJobs>(
        {transfer::move(loop),
         {transfer::move(root), transfer::move(query), transfer::move(active)}},
        transfer::move(port),
        [done = transfer::move(done)](std::variant<packages::Outcome, int> result) {
            if (auto* error = std::get_if<int>(&result))
                done(packages::Failure{"package observation submission failed", *error});
            else
                done(std::get<packages::Outcome>(transfer::move(result)));
        });
}
Enqueue submit_write(QueuePort loop, Port<config::packages::job::Stored> port, std::string root,
                     config::packages::job::Write request, WriteDone done) noexcept {
    namespace job = config::packages::job;
    if (!done || root.empty())
        return Enqueue::invalid;
    auto id = request.id;
    auto revision = request.revision;
    return run<Persist>(
        {transfer::move(loop), {transfer::move(root), transfer::move(request)}},
        transfer::move(port),
        [id = transfer::move(id), revision,
         done = transfer::move(done)](std::variant<job::Stored, int> result) {
            if (auto* error = std::get_if<int>(&result))
                done(job::Stored{
                    id, revision, job::Publication::absent,
                    config::packages::Failure{"package persistence submission failed", *error}});
            else
                done(std::get<job::Stored>(transfer::move(result)));
        });
}
}
namespace pal::native_v1::bootstrap::package_publication {
Enqueue submit(lane::QueuePort loop, lane::Port<Work::Result> port, Work work,
               std::function<void(Joined)> done) noexcept {
    if (!done)
        return Enqueue::invalid;
    return lane::run<Work>({transfer::move(loop), transfer::move(work)}, transfer::move(port),
                           transfer::move(done));
}
}
namespace pal::native_v1::bootstrap::package_activation {
Enqueue submit(lane::QueuePort loop, lane::Port<Scan::Result> port, Scan scan, Scanned done) {
    if (!done || scan.root.empty())
        return Enqueue::invalid;
    return lane::run<Scan>({transfer::move(loop), transfer::move(scan)}, transfer::move(port),
                           [done = transfer::move(done)](std::variant<Scan::Result, int> reply) {
                               if (auto* error = std::get_if<int>(&reply))
                                   return done(
                                       pkg::Failure{"Package scan worker unavailable", *error});
                               done(std::get<Scan::Result>(transfer::move(reply)));
                           });
}
}
namespace pal::native_v1::bootstrap::package_removal {
Enqueue submit(lane::QueuePort loop, lane::Port<Work::Result> port, Work work,
               std::function<void(Joined)> done) noexcept {
    if (!done)
        return Enqueue::invalid;
    return lane::run<Work>({transfer::move(loop), transfer::move(work)}, transfer::move(port),
                           transfer::move(done));
}
}
