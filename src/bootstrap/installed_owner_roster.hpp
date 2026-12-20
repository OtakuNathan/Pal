#pragma once
#include "cold_restore.hpp"
#include "configuration_query.hpp"
#include "plugin_inventory.hpp"
namespace pal::native_v1::bootstrap {
// One cold selection, not inferred from a checkpoint or language image.
struct InstalledOwnerRoster {
    InstalledPassiveRoster passive;
    CacheControlMount cache_control;
    config::plugins::Roster declarations;
};
}
