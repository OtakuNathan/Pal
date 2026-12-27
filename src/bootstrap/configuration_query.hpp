#pragma once
#include "pal_native/cache_configuration_values.hpp"
#include "../history/memory_index_refresh.hpp"
#include "../history/memory_swap_status_values.hpp"
#include <array>
#include <optional>
#include <string_view>

namespace pal::native_v1::bootstrap {
// Closed, human-only surface. Both the local client and the listener use
// this declaration; parameters are restricted to the typed cache patch
// and the exact optional Memory provider identity.
enum class CacheControlMount { absent, configured };
enum class ConfigurationQuery {
    identity_inspect,
    identity_refresh,
    control_inspect,
    cache_inspect,
    cache_configure,
    memory_providers,
    memory_inspect,
    memory_refresh,
    memory_swap_status,
    memory_swap_cancel,
    memory_swap_resume,
    memory_swap_start,
    memory_attach,
    memory_detach,
    plugins_inspect
};
[[nodiscard]] constexpr std::string_view configuration_method(ConfigurationQuery value) noexcept {
    switch (value) {
    case ConfigurationQuery::identity_inspect:
        return "identity.inspect";
    case ConfigurationQuery::identity_refresh:
        return "identity.refresh";
    case ConfigurationQuery::control_inspect:
        return "control.inspect";
    case ConfigurationQuery::cache_inspect:
        return "cache_reminder.inspect";
    case ConfigurationQuery::cache_configure:
        return "cache_reminder.configure";
    case ConfigurationQuery::memory_providers:
        return "memory.providers";
    case ConfigurationQuery::memory_inspect:
        return "memory.inspect";
    case ConfigurationQuery::memory_refresh:
        return "memory.refresh-indexes";
    case ConfigurationQuery::memory_swap_status:
        return "memory.swap-status";
    case ConfigurationQuery::memory_swap_cancel:
        return "memory.swap-cancel";
    case ConfigurationQuery::memory_swap_resume:
        return "memory.swap-resume";
    case ConfigurationQuery::memory_swap_start:
        return "memory.swap";
    case ConfigurationQuery::memory_attach:
        return "memory.attach";
    case ConfigurationQuery::memory_detach:
        return "memory.detach";
    case ConfigurationQuery::plugins_inspect:
        return "plugins.inspect";
    }
    return {};
}
inline constexpr std::array configuration_queries{
    ConfigurationQuery::identity_inspect,   ConfigurationQuery::identity_refresh,
    ConfigurationQuery::control_inspect,    ConfigurationQuery::cache_inspect,
    ConfigurationQuery::cache_configure,    ConfigurationQuery::memory_providers,
    ConfigurationQuery::memory_inspect,     ConfigurationQuery::memory_refresh,
    ConfigurationQuery::memory_swap_status, ConfigurationQuery::memory_swap_cancel,
    ConfigurationQuery::memory_swap_resume, ConfigurationQuery::memory_swap_start,
    ConfigurationQuery::memory_attach,      ConfigurationQuery::memory_detach,
    ConfigurationQuery::plugins_inspect};
[[nodiscard]] constexpr bool cache_control_query(ConfigurationQuery value) noexcept {
    return value == ConfigurationQuery::cache_inspect ||
           value == ConfigurationQuery::cache_configure;
}
[[nodiscard]] constexpr bool memory_swap_query(ConfigurationQuery query) noexcept {
    return query == ConfigurationQuery::memory_swap_status ||
           query == ConfigurationQuery::memory_swap_cancel ||
           query == ConfigurationQuery::memory_swap_resume ||
           query == ConfigurationQuery::memory_swap_start;
}
enum class ProviderLifecycleAction { attach, detach };
struct ProviderLifecycleRequest {
    std::string provider;
    ProviderLifecycleAction action;
};
enum class ProviderLifecycleCode { complete, refused, unconfirmed };
struct ProviderLifecycleReceipt {
    ProviderLifecycleCode code;
    std::string provider;
    bool mounted = false;
    std::string diagnostic{};
};
[[nodiscard]] constexpr ConfigurationQuery
provider_method(ProviderLifecycleAction action) noexcept {
    return action == ProviderLifecycleAction::attach ? ConfigurationQuery::memory_attach
                                                     : ConfigurationQuery::memory_detach;
}
[[nodiscard]] constexpr bool memory_provider_query(ConfigurationQuery query) noexcept {
    return query == ConfigurationQuery::memory_attach || query == ConfigurationQuery::memory_detach;
}
[[nodiscard]] constexpr bool memory_mutating_query(ConfigurationQuery query) noexcept {
    return memory_provider_query(query) || query == ConfigurationQuery::memory_refresh ||
           query == ConfigurationQuery::memory_swap_cancel ||
           query == ConfigurationQuery::memory_swap_resume ||
           query == ConfigurationQuery::memory_swap_start;
}
[[nodiscard]] constexpr ConfigurationQuery
swap_method(memory::l3_inventory::SwapControl action) noexcept {
    using C = memory::l3_inventory::SwapControl;
    return action == C::start    ? ConfigurationQuery::memory_swap_start
           : action == C::pause  ? ConfigurationQuery::memory_swap_cancel
           : action == C::resume ? ConfigurationQuery::memory_swap_resume
                                 : ConfigurationQuery::memory_swap_status;
}
[[nodiscard]] constexpr std::optional<ConfigurationQuery>
configuration_query(std::string_view name) noexcept {
    for (auto value : configuration_queries)
        if (name == configuration_method(value))
            return value;
    return {};
}
}
