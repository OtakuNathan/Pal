#pragma once
#include "installed_plugin_registry.hpp"
#include "pal_native/resident.hpp"
#include <functional>

struct uv_loop_s;
namespace pal::native_v1::bootstrap::plugin_inventory_work {
using Done = std::function<void(InstalledRegistryObservation)>;
// The common resident retains the exact configuration lease until this
// read-only FF/libuv work receipt joins. No plugin import or callback.
Enqueue submit(uv_loop_s&, std::string root, Done) noexcept;
}
