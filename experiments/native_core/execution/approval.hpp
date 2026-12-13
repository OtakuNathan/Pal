#pragma once
#include "../control/pending_control.hpp"
#include <chrono>

namespace pal::native_v1::execution {
enum class Consent : unsigned { unavailable, approved, denied, expired, cancelled };
class Approval final {
  control::PendingControls pending_;
  control::PendingKey key_;
  std::string id_;
  std::uint64_t deadline_{}, token_{};

  static std::uint64_t now() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

public:
  Approval(std::string id, std::string binding, unsigned ttl_ms) noexcept
      : key_{std::move(binding), "execution"}, id_(std::move(id)), deadline_(now() + ttl_ms) {
    if(!ttl_ms || ttl_ms > 300000 || key_.scope.size() != 64 || id_.size() != 32) return;
    auto result = pending_.publish({key_, id_, deadline_, true, control::PendingStage::waiting});
    if(result.code == control::PendingCode::ok) token_ = result.token;
  }
  Approval(Approval const&) = delete;
  Approval& operator=(Approval const&) = delete;
  [[nodiscard]] Consent settle(std::string id, std::string binding, Consent decision) noexcept {
    using namespace control;
    auto time = now();
    if(!token_) return Consent::unavailable;
    if(id != id_ || binding != key_.scope) decision = Consent::cancelled;
    if(time >= deadline_) decision = Consent::expired;
    if(decision == Consent::approved) {
      auto fresh = pending_.transition({key_, id_, token_, PendingEvent::begin, time});
      if(fresh.code != PendingCode::ok || fresh.stage != PendingStage::executing) decision = Consent::unavailable;
    }
    auto retired = pending_.transition({key_, id_, token_, time >= deadline_ ? PendingEvent::expire : PendingEvent::remove, time});
    if(retired.code != PendingCode::ok || retired.retired != token_) return Consent::unavailable;
    return decision;
  }
};
}
