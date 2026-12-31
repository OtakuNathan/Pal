#pragma once
#include "sidecar_device.hpp"
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap::sidecar_host {
struct RetainedInput {
  std::deque<QueuedHumanInput> messages;
  std::map<std::string, std::pair<Id, std::string>> targets;
};
struct ChannelRecovery {
  std::map<std::string, RetainedInput> inbox;
  std::map<std::string, std::string> admitted;
  std::set<std::string> isolated;
};
port::Owner<HumanQueuePort> channel_port(DevicePost post, LanguageRuntimeOptions runtime, std::string ticket, channel::CommandMenu menu,
                                         ChannelGeneration generation, ChannelRecovery* recovery) noexcept;
bool channel_menu(DevicePost post, ChannelGeneration generation, channel::CommandMenu menu) noexcept;
void request_release(uv_loop_t*, DevicePost, ChannelGeneration, ChannelRecovery*, Released) noexcept;
ChannelRelease channel_release(DevicePost post, ChannelGeneration generation) noexcept;
}
