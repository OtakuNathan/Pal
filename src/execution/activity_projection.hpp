#pragma once
#include "pal_native/prompt_ir.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::execution {
// Only host-owned static functions can occupy this slot. A sidecar supplies
// data, never a pointer. The result lease ends with the synchronous projection.
using ActivityResult = lease::access::shared_access<ir::ToolResult const>;
using ActivityProjector = ir::Json (*)(ActivityResult);
}
