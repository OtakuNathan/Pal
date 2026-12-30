#pragma once
#include "native_tool_execution.hpp"
#include "review_provider.hpp"
#include "text_exchange.hpp"

namespace pal::native_v1::bootstrap::memory_maintenance {
// This is the store protocol accepted by the current maintenance adapter.
// A manifest alone cannot grant write access to a different live store.
inline bool compatible(std::string_view provider) noexcept { return provider == "sqlite_vec_l3"; }
inline bool accepts(ReviewProviderRegistration const* item) noexcept {
  return compatible(item->provider) && item->plugin == item->provider && item->module == "pal.plugins.l3.native_review_facade" && item->version == "0.1.1" &&
         item->index_refresh;
}
using Open = std::function<int(ControlTextAccess, std::vector<PluginTextGrant>, ControlTextJoin)>;
inline void bind(NativeToolHostOptions* tools, std::string id, ControlReviewSchedule schedule, Open open, ControlTextCapture capture) {
  tools->control_reviews.emplace(id, ControlReviewBinding{"memory_dreaming", transfer::move(schedule)});
  tools->control_captures.emplace(id, transfer::move(capture));
  tools->control_text.emplace(transfer::move(id), [open = transfer::move(open)](ControlTextAccess input, ControlTextJoin joined) -> int {
    if(input.endpoints.empty() || input.endpoints.size() > 2) return UV_EBUSY;
    auto scope = "memory:dreaming:" + input.token;
    std::vector<PluginTextGrant> grants{{scope, "memory_dreaming_merge", input.endpoints.front()}, {scope, "memory_dreaming_review", input.endpoints.back()}};
    return open(transfer::move(input), transfer::move(grants), transfer::move(joined));
  });
}
inline auto join(ControlTextJoin joined) {
  return [joined = transfer::move(joined)](TextExchangeJoin result) {
    if(result.code == TextExchangeCode::joined && !result.cleanup && !result.disconnect && result.outstanding.empty()) return joined({});
    joined(ControlTextFault{"Text exchange failed (" + std::to_string(static_cast<int>(result.code)) + "," + std::to_string(result.system) + "," +
                            std::to_string(result.cleanup) + "," + std::to_string(result.disconnect) + "). Submission may be unknown."});
  };
}
}
