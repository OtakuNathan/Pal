#pragma once
#include "hub_directory.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::channel {
// The stable resident owns HubDirectory. Its local adapter group receives unique,
// same-lane authority until every physical hub has joined.
// This is not shared ownership or a multi-adapter execution contract.
using HubDirectoryAccess = lease::access::exclusive_access<HubDirectory>;
}
