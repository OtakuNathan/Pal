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
struct Intent {
    bool explicit_present, explicit_truthy, explicit_true;
    std::optional<std::uint64_t> authorized_ceiling;
};
using Selection = std::variant<Input, Intent>;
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
    if (!std::holds_alternative<ir::ProviderItemReceipts>(access->owner.committed_items))
        return false;
    auto count = std::get<ir::ProviderItemReceipts>(access->owner.committed_items).size();
    bool committed = false;
    for (std::size_t i = 0; i < count; ++i)
        if (std::get<ir::ProviderItemReceipts>(access->owner.committed_items)[i].kind ==
            ir::AssistantItemKind::tool_call) {
            committed = true;
            break;
        }
    if (!committed)
        return false;
    for (std::size_t i = 0; i < access->parts.size(); ++i)
        if (std::holds_alternative<ir::ToolCall>(access->parts[i]))
            return true;
    return false;
}
inline bool response_committed_tools(ir::ResponseRef value) noexcept {
    return value && committed_tools(lease::access::make_ro(value->message));
}
static_assert(!compile({true, false, false, false, 100, 200, 400, 1}).enabled);
static_assert(compile({true, true, true, true, 100, 200, 400, 1}).enabled);
}
