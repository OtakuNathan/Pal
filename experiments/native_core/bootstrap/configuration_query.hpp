#pragma once
#include "pal_native/cache_configuration_values.hpp"
#include <initializer_list>
#include <optional>
#include <string_view>

namespace pal::native_v1::bootstrap {
// Closed, human-only surface. Both the local client and the listener use
// this declaration; only the fixed typed cache patch has parameters.
enum class ConfigurationQuery { identity_inspect, identity_refresh, control_inspect, cache_inspect, cache_configure };
[[nodiscard]] constexpr std::string_view configuration_method(ConfigurationQuery value) noexcept {
  switch(value) {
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
  }
  return {};
}
[[nodiscard]] constexpr std::optional<ConfigurationQuery> configuration_query(std::string_view name) noexcept {
  for(auto value : {ConfigurationQuery::identity_inspect, ConfigurationQuery::identity_refresh, ConfigurationQuery::control_inspect,
                    ConfigurationQuery::cache_inspect, ConfigurationQuery::cache_configure})
    if(name == configuration_method(value)) return value;
  return {};
}
}
