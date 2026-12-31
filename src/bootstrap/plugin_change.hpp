#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <map>
#include <set>
#include "../channel/local_endpoint.hpp"
#include <optional>

namespace pal::native_v1::bootstrap {
enum class ToolPluginAction { attach, detach, reload, enable, disable };
struct ToolPluginReceipt {
  bool ok, changed, logical_unload_committed, attached;
  std::uint64_t generation;
  std::string diagnostic;
  bool enabled = true, preference_unknown = false, reconciliation_only = false;
};

using PluginChangeDone = std::function<void(ToolPluginReceipt)>;
enum class ChannelOrigin { external, builtin };
struct ChannelProvider {
  std::string version;
  bool enabled;
  ChannelOrigin origin = ChannelOrigin::external;
  bool default_enabled = true;
  std::string load_error{};
};
// Produced by the installed inventory worker. No transport or executable
// entrypoint is accepted from the management request.
struct ChannelAdmission {
  std::vector<channel::ExternalChannelKind> kinds;
  std::vector<channel::ExternalChannelDeclaration> endpoints;
  bool composite{};
};
struct ChannelPluginPort {
  std::map<std::string, ChannelProvider> providers;
  std::function<void(std::string, ToolPluginAction, PluginChangeDone)> change;
  std::function<std::optional<ToolPluginReceipt>(std::string)> initial{};
  std::set<std::string> unavailable{};
  std::function<std::optional<std::string>(ChannelAdmission)> admit{};
};
}
