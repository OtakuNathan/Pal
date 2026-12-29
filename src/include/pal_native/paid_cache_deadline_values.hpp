#pragma once
#include "pal_native/cache_deadline_values.hpp"
#include "pal_native/keepalive_account_values.hpp"

namespace pal::native_v1::model::keepalive {
// Detached timer identity, not a Book permit. The model lane must
// re-observe the exact carrier and account before any paid action.
struct DeadlineKey {
    reminder::DeadlineKey anchor;
    std::uint64_t account, carrier;
    std::string turn;
    friend bool operator==(DeadlineKey, DeadlineKey) = default;
};
enum class DeadlineRefusal {
    invalid,
    disabled,
    no_estimate,
    absent,
    stale,
    expired,
    insufficient_context,
    unavailable,
    no_action
};
struct DeadlinePlan {
    DeadlineKey key;
    Decision action;
    double notice_at, expires_at;
    std::uint64_t target, attempts, renewals;
};
using DeadlineResult = std::variant<DeadlinePlan, DeadlineRefusal>;
}
