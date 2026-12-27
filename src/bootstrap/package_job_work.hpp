#pragma once
#include "../config/package_hook.hpp"
#include "plugin_inventory_work.hpp"
#include <lease/lease.hpp>
#include <functional>
struct uv_loop_s;
namespace pal::native_v1::bootstrap::plugin_inventory_work {
namespace packages = config::packages;
using PrepareDone = std::function<void(packages::Preparation)>;
using PrepareSlot = Slot<packages::Preparation>;
struct PrepareWork {
    using Result = packages::Preparation;
    std::string root;
    packages::job::Prepare request;
    packages::Distribution distribution;
    std::stop_token stop;
    Result apply() {
        return packages::prepare(std::exchange(root, {}), std::exchange(request, {}),
                                 packages::distribution_ports(std::exchange(distribution, {})),
                                 stop);
    }
};
Enqueue submit_prepare(QueuePort, Port<packages::Preparation>, PrepareWork, PrepareDone) noexcept;
using ReadDone = std::function<void(packages::Outcome)>;
using ReadSlot = Slot<packages::Outcome>;
Enqueue submit_read(QueuePort, Port<packages::Outcome>, std::string root, packages::Jobs jobs,
                    std::optional<std::string> active, ReadDone done) noexcept;
using WriteDone = std::function<void(config::packages::job::Stored)>;
// The loop owner drains the accepted libuv request before it can close.
// The FF worker only accesses its owning path and record values.
using WriteSlot = Slot<config::packages::job::Stored>;
Enqueue submit_write(QueuePort, Port<config::packages::job::Stored>, std::string root,
                     config::packages::job::Write request, WriteDone done) noexcept;
}
