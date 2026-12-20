#pragma once
#include "sidecar_device.hpp"
#include "physical_language_image.hpp"

namespace pal::native_v1::bootstrap::sidecar_host {
std::unique_ptr<HumanQueuePort> channel_port(DevicePost post, LanguageRuntimeOptions runtime,
                                             std::string ticket, channel::CommandMenu menu,
                                             ChannelGeneration generation) noexcept;
bool channel_menu(DevicePost post, ChannelGeneration generation,
                  channel::CommandMenu menu) noexcept;
ChannelRelease channel_release(DevicePost post, ChannelGeneration generation) noexcept;
}
