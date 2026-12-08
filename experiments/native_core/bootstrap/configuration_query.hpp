#pragma once
#include <initializer_list>
#include <optional>
#include <string_view>

namespace pal::native_v1::bootstrap {
// Closed, human-only surface. Both the local client and the listener use
// this declaration; no caller-supplied method or parameters are forwarded.
enum class ConfigurationQuery { identity_inspect, identity_refresh, control_inspect };
[[nodiscard]] constexpr std::string_view configuration_method(ConfigurationQuery value) noexcept {
  switch(value) {
  case ConfigurationQuery::identity_inspect:
    return "identity.inspect";
  case ConfigurationQuery::identity_refresh:
    return "identity.refresh";
  case ConfigurationQuery::control_inspect:
    return "control.inspect";
  }
  return {};
}
[[nodiscard]] constexpr std::optional<ConfigurationQuery> configuration_query(std::string_view name) noexcept {
  for(auto value : {ConfigurationQuery::identity_inspect, ConfigurationQuery::identity_refresh, ConfigurationQuery::control_inspect})
    if(name == configuration_method(value)) return value;
  return {};
}
}
