#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
namespace pal::native_v1::bootstrap {
// Fixed physical projection, never a generic send or model/tool surface.
enum class CacheNoticeFallback { none, no_eligible_keepalive_anchor, renewal_not_confirmed, reasoning_removed };
struct CacheNoticeCard {
  std::string identity, compact, dismiss, disable;
  std::uint64_t context_tokens, remaining_seconds;
  CacheNoticeFallback fallback = CacheNoticeFallback::none;
};
struct CacheNoticeWithdraw {
  std::string identity;
};
using CacheNoticeProjection = std::variant<CacheNoticeCard, CacheNoticeWithdraw>;
enum class CacheNoticeSubmission { accepted, absent, unconfirmed };
inline constexpr std::string_view cache_notice_reason(CacheNoticeFallback value) noexcept {
  switch(value) {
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
