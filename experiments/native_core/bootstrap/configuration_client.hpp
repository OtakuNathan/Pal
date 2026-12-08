#pragma once
#include "configuration_query.hpp"
#include <cstdint>
#include <string>

namespace pal::native_v1::bootstrap {
// A one-shot, explicitly invoked local human CLI. The resident's own IO
// remains on its existing libuv/FF owner; this process does not host it.
int configuration_cli(std::string root, ConfigurationQuery query, bool json, std::uint32_t timeout_ms);
}
