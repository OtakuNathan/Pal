#pragma once
#include "../control/pending_control.hpp"
#include "pal_native/text_trim.hpp"
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <utility>

namespace pal::native_v1::execution {
enum class Consent : unsigned { unavailable, approved, denied, expired, cancelled };
class Approval final {
  using Clock = std::chrono::steady_clock;
  using Seconds = std::chrono::duration<double>;
  control::PendingControls pending_;
  control::PendingKey key_{"", "execution"};
  std::string id_;
  std::uint64_t deadline_{}, token_{};
  double expires_{};
  bool expired_at_issue_{};
  std::chrono::time_point<Clock, Seconds> stop_{};
  static double wall() noexcept { return Seconds(std::chrono::system_clock::now().time_since_epoch()).count(); }
  static std::uint64_t now() noexcept { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }
  template <std::size_t N> static std::string hex(std::array<unsigned char, N> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(2 * N);
    for(auto byte : bytes) {
      result += digits[byte >> 4];
      result += digits[byte & 15];
    }
    return result;
  }
  static std::string digest(std::string operation, std::string prompt) {
    // Length framing keeps the displayed operation unambiguous even with
    // arbitrary Unicode or delimiters inside the normalized arguments.
    auto bytes = std::to_string(operation.size()) + ":" + operation + prompt;
    std::array<unsigned char, 32> sum{};
    unsigned length{};
    if(EVP_Digest(bytes.data(), bytes.size(), sum.data(), &length, EVP_sha256(), nullptr) != 1 || length != sum.size()) return {};
    return hex(sum);
  }

public:
  Approval(std::string operation, std::string prompt, double requested) noexcept {
    if(!std::isfinite(requested) || operation.empty() || text::strip(prompt).empty()) return;
    auto start = Clock::now();
    double epoch = wall();
    auto remaining = std::min(300.0, requested - epoch);
    if(remaining <= 0) {
      expires_ = requested;
      expired_at_issue_ = true;
      return;
    }
    expires_ = std::min(requested, epoch + remaining);
    stop_ = start + Seconds(remaining);
    deadline_ = static_cast<std::uint64_t>(std::ceil(stop_.time_since_epoch().count() * 1000));
    key_.scope = digest(std::move(operation), std::move(prompt));
    std::array<unsigned char, 16> nonce{};
    if(key_.scope.empty() || RAND_bytes(nonce.data(), nonce.size()) != 1) return;
    id_ = hex(nonce);
    auto result = pending_.publish({key_, id_, deadline_, true, control::PendingStage::waiting});
    if(result.code == control::PendingCode::ok) token_ = result.token;
  }
  Approval(Approval const&) = delete;
  Approval& operator=(Approval const&) = delete;
  std::string identity() const { return token_ ? id_ : std::string{}; }
  double expires_at() const noexcept { return expires_; }
  double remaining() const noexcept {
    if(!token_) return expired_at_issue_ ? 0 : -1;
    return std::max(0.0, std::min(expires_ - wall(), (stop_ - Clock::now()).count()));
  }
  [[nodiscard]] Consent settle(std::string id, std::string operation, std::string prompt, Consent decision) noexcept {
    using namespace control;
    if(!token_) return Consent::unavailable;
    auto binding = digest(std::move(operation), std::move(prompt));
    if(id != id_ || binding != key_.scope) decision = Consent::cancelled;
    auto time = now();
    if(time >= deadline_ || remaining() <= 0) decision = Consent::expired;
    if(decision == Consent::approved) {
      auto fresh = pending_.transition({key_, id_, token_, PendingEvent::begin, time});
      if(fresh.code != PendingCode::ok || fresh.stage != PendingStage::executing) decision = Consent::unavailable;
    }
    auto token = std::exchange(token_, 0);
    auto retired = pending_.transition({key_, id_, token, time >= deadline_ ? PendingEvent::expire : PendingEvent::remove, time});
    if(retired.code != PendingCode::ok || retired.retired != token) return Consent::unavailable;
    return decision;
  }
};
}
