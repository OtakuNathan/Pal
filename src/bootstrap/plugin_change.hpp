#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <map>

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
};
struct ChannelPluginPort {
    std::map<std::string, ChannelProvider> providers;
    std::function<void(std::string, ToolPluginAction, PluginChangeDone)> change;
};
}
