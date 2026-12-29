#pragma once
#include <array>
#include <cstdint>

namespace pal::native_v1::bootstrap {
// One generation-local value. Only the transport knows how a capability
// was negotiated. Live readiness and queue pressure remain separate.
enum class ChannelCapabilities : std::uint64_t {
    none = 0,
    interaction = 1ULL << 0,
    sleep_notice = 1ULL << 1,
    model_confirmation = 1ULL << 2,
    cache_notice = 1ULL << 3,
    cache_hot_result = 1ULL << 4,
    reset_confirmation = 1ULL << 5,
    model_menu = 1ULL << 6,
    control_panel = 1ULL << 7,
    task_notice = 1ULL << 8
};
[[nodiscard]] constexpr ChannelCapabilities operator|(ChannelCapabilities a,
                                                      ChannelCapabilities b) noexcept {
    return static_cast<ChannelCapabilities>(static_cast<std::uint64_t>(a) |
                                            static_cast<std::uint64_t>(b));
}
[[nodiscard]] constexpr bool supports(ChannelCapabilities capabilities,
                                      ChannelCapabilities feature) noexcept {
    return (static_cast<std::uint64_t>(capabilities) & static_cast<std::uint64_t>(feature)) != 0;
}
inline constexpr auto control_cards =
    ChannelCapabilities::model_confirmation | ChannelCapabilities::reset_confirmation |
    ChannelCapabilities::model_menu | ChannelCapabilities::control_panel;
}
