#pragma once
#include "installed_plugin_registry.hpp"
#include "loop_work.hpp"
#include "pal_native/resident.hpp"
namespace pal::native_v1::bootstrap::plugin_inventory_work {
using loop_work::Port;
using loop_work::Slot;
using loop_work::QueuePort;
using loop_work::WorkQueue;
using Done = std::function<void(InstalledRegistryObservation)>;
using InventorySlot = Slot<InstalledRegistryObservation>;
Enqueue submit(QueuePort, Port<InstalledRegistryObservation>, std::string root, Done) noexcept;
}
