#pragma once
#include "configuration_query.hpp"
#include <cstdint>
#include <string>

namespace pal::native_v1::bootstrap {
// A one-shot, explicitly invoked local human CLI. The resident's own IO
// remains on its existing libuv/FF owner; this process does not host it.
int configuration_cli(std::string root, ConfigurationQuery query, bool json,
                      std::uint32_t timeout_ms);
int configuration_memory_live(std::string root, bool providers, std::optional<std::string> provider,
                              bool json, std::uint32_t timeout_ms);
int configuration_memory_provider_lifecycle_live(std::string root, ProviderLifecycleRequest,
                                                 bool json, std::uint32_t timeout_ms);
int configuration_memory_swap_status_live(std::string root, memory::l3_inventory::SwapStatusQuery,
                                          bool json, std::uint32_t timeout_ms);
int configuration_memory_refresh_live(std::string root, memory::index_refresh::Request request,
                                      bool json, std::uint32_t timeout_ms);
int configuration_cache_live(std::string root, model::cache_configuration::Patch patch, bool json,
                             std::uint32_t timeout_ms);
}
