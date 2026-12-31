#pragma once
#include "bunshin/role_image.hpp"

namespace pal::native_v1::plugins {
// Pick the trusted local role runtime at build time. A device's runtime
// capabilities do not confer authority to choose a new executable.
using WorkflowImage = bunshin::RoleImage;
}
