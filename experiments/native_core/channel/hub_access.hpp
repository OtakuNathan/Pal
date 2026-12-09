#pragma once
#include "hub_directory.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::channel {
// The stable resident owns HubDirectory. Its one currently mounted local
// adapter receives unique, same-lane authority until physical retirement.
// This is not shared ownership or a multi-adapter execution contract.
using HubDirectoryAccess = lease::access::exclusive_access<HubDirectory>;
}
