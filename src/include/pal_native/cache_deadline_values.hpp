#pragma once
#include "pal_native/cache_configuration_values.hpp"
#include <cstdint>
#include <string>
#include <variant>
namespace pal::native_v1::model::reminder {
// Detached, observer-only schedule. None of these values is permission
// to submit a generation, renew a cache, or compact recorded history.
enum class DeadlineRefusal { invalid, disabled, absent, expired, insufficient_context };
struct DeadlineKey {
    std::uint64_t catalogue;
    std::string scope, binding, epoch, endpoint;
    friend bool operator==(DeadlineKey, DeadlineKey) = default;
};
struct DeadlinePlan {
    DeadlineKey key;
    double notice_at, expires_at; // absolute monotonic instants
    std::uint64_t context_tokens;
    cache_configuration::Mode mode; // keep-alive still needs independent paid-action evidence
};
using DeadlineResult = std::variant<DeadlinePlan, DeadlineRefusal>;
}
