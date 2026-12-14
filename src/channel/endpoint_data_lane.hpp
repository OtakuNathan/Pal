#pragma once
#include "endpoint_data.hpp"
#include "../detail/fixed_storage_lane.hpp"
namespace pal::native_v1::channel::endpoint_data {
using Lane = ::pal::native_v1::detail::FixedStorageLane<Owner, Command, Reply, Status, Code>;
}
