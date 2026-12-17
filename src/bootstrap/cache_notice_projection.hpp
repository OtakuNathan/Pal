#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
namespace pal::native_v1::bootstrap {
// Fixed physical projection, never a generic send or model/tool surface.
enum class CacheNoticeFallback {
    none,
    no_eligible_keepalive_anchor,
    renewal_not_confirmed,
    reasoning_removed
};
struct CacheNoticeCard {
    std::string identity, compact, dismiss, disable;
    std::uint64_t context_tokens, remaining_seconds;
    CacheNoticeFallback fallback = CacheNoticeFallback::none;
};
struct CacheNoticeWithdraw {
    std::string identity;
};
// A detached, one-shot result of the fixed native hot Compact transaction.
// The optional projection belongs to the Memory review owner, not a
// caller-provided message or a second model invocation.
enum class CacheHotOutcome { compacted, unavailable, failed };
struct CacheHotResult {
    std::string identity;
    CacheHotOutcome outcome;
    std::optional<std::string> proposal;
    bool proposal_unconfirmed = false;
};
using CacheNoticeProjection = std::variant<CacheNoticeCard, CacheNoticeWithdraw, CacheHotResult>;
inline constexpr std::string_view cache_hot_outcome(CacheHotOutcome value) noexcept {
    switch (value) {
    case CacheHotOutcome::compacted:
        return "compacted";
    case CacheHotOutcome::unavailable:
        return "unavailable";
    case CacheHotOutcome::failed:
        return "failed";
    }
    return {};
}
enum class CacheNoticeSubmission { accepted, absent, unconfirmed };
inline constexpr std::string_view cache_notice_reason(CacheNoticeFallback value) noexcept {
    switch (value) {
    case CacheNoticeFallback::none:
        return "none";
    case CacheNoticeFallback::no_eligible_keepalive_anchor:
        return "no_eligible_keepalive_anchor";
    case CacheNoticeFallback::renewal_not_confirmed:
        return "renewal_not_confirmed";
    case CacheNoticeFallback::reasoning_removed:
        return "reasoning_removed";
    }
    return {};
}
}
