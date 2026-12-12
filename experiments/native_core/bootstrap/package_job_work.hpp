#pragma once
#include "../config/package_job.hpp"
#include "plugin_inventory_work.hpp"
#include <lease/lease.hpp>
#include <functional>
struct uv_loop_s;
namespace pal::native_v1::bootstrap::plugin_inventory_work {
namespace packages = config::packages;
using ReadDone = std::function<void(packages::Outcome)>;
using ReadSlot = Slot<packages::Outcome>;
Enqueue submit_read(uv_loop_s&, Port<packages::Outcome>, std::string root, packages::Jobs jobs, std::optional<std::string> active, ReadDone done) noexcept;
using WriteDone = std::function<void(config::packages::job::Stored)>;
// The loop owner drains the accepted libuv request before it can close.
// The FF worker only accesses its owning path and record values.
using WriteSlot = Slot<config::packages::job::Stored>;
Enqueue submit_write(uv_loop_s&, Port<config::packages::job::Stored>, std::string root, config::packages::job::Write request, WriteDone done) noexcept;
}
