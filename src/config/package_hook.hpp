#pragma once
#include "package_prepare.hpp"
namespace pal::native_v1::config::packages {
// Host-owned installation paths, never derived from tool arguments.
struct Distribution {
    std::string python, source_root;
    unsigned timeout_ms = 900000;
};
[[nodiscard]] PreparePorts distribution_ports(Distribution distribution);
}
