#pragma once
#include "pal_native/prompt_ir.hpp"
#include <algorithm>
#include <cstdint>

namespace pal::native_v1::model::recovery_policy {
// Mechanism only: the endpoint supplies its configured recovery preferences.
inline constexpr std::uint64_t output_limit = 65535;
struct Input {
    bool enabled, explicit_present, explicit_truthy, explicit_true;
    std::uint64_t requested, endpoint_default, upper, continuations;
};
struct Decision {
    bool enabled;
    std::uint64_t upper, continuations;
};
inline constexpr Decision compile(Input value) noexcept {
    bool enabled = value.explicit_present ? value.explicit_truthy : value.enabled;
    if (value.endpoint_default &&
        value.requested < std::min(output_limit, value.endpoint_default) && !value.explicit_true)
        enabled = false;
    auto upper = std::min(output_limit, std::max(value.requested, value.upper));
    return {enabled && (upper > value.requested || value.continuations != 0), upper,
            value.continuations};
}
inline bool committed_tools(lease::access::shared_access<ir::Message const> access) noexcept {
    return access.read([](ir::Message const& message) {
        auto items = message.metadata.find("committed_items");
        return items != message.metadata.end() && items->is_array() &&
               std::any_of(items->begin(), items->end(),
                           [](auto const& item) {
                               if (!item.is_object())
                                   return false;
                               auto kind = item.find("item_kind");
                               return kind != item.end() && kind->is_string() &&
                                      *kind == "tool_call";
                           }) &&
               std::any_of(message.parts.begin(), message.parts.end(), [](auto const& part) {
                   return std::holds_alternative<ir::ToolCall>(part);
               });
    });
}
inline bool response_committed_tools(ir::ResponseRef value) noexcept {
    return value && committed_tools(lease::access::make_ro(value->message));
}
static_assert(!compile({true, false, false, false, 100, 200, 400, 1}).enabled);
static_assert(compile({true, true, true, true, 100, 200, 400, 1}).enabled);
}
