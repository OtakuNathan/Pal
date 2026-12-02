#include "stagnation.hpp"
#include <algorithm>
#include <utility>
#if defined(PAL_NATIVE_REQUIRE_STAGNATION_NOEXCEPT) && defined(__cpp_exceptions)
#error "Turn stagnation business code must build without exceptions"
#endif

namespace pal::native_v1::turn_guard {
Stamp const& Guard::Window::from_back(std::size_t offset) const noexcept {
  // Synchronous implementation borrow; never retained across a write.
  const auto index = next_ >= offset ? next_ - offset : data_.size() - (offset - next_);
  return data_[index];
}
void Guard::Window::append(Stamp stamp) noexcept {
  if(data_.size() < max_) {
    data_.push_back(std::move(stamp));
    next_ = data_.size() == max_ ? 0 : data_.size();
  } else {
    data_[next_] = std::move(stamp);
    next_ = next_ + 1 == max_ ? 0 : next_ + 1;
  }
}
bool Guard::Window::last_repeated() const noexcept { return data_.size() >= 2 && from_back(1) == from_back(2); }
Verdict Guard::Window::evaluate(Policy policy) const noexcept {
  Verdict result;
  result.last_repeated = last_repeated();
  auto capture = [&](Kind kind, std::size_t length) {
    result.kind = kind;
    result.matched.reserve(length);
    for(std::size_t offset = length; offset; --offset) result.matched.push_back(from_back(offset).signature);
    return std::move(result);
  };
  if(data_.size() >= policy.repeat) {
    bool same = true;
    for(std::size_t offset = 2; offset <= policy.repeat; ++offset) {
      if(from_back(offset) != from_back(1)) {
        same = false;
        break;
      }
    }
    if(same) return capture(Kind::repeat, policy.repeat);
  }
  if(data_.size() < policy.oscillation) return result;
  const auto n = policy.oscillation;
  // Legacy positive windows shorter than four can be configured. They
  // admit all non-matching observations but the old predicate cannot
  // index the missing ABAB positions on a candidate match. Keep that
  // observable refusal explicit rather than reading outside the window.
  if(n < 4) {
    bool missing_position = n == 2 && from_back(2).signature != from_back(1).signature;
    if(n == 3) missing_position = from_back(3).signature == from_back(1).signature && from_back(3).signature != from_back(2).signature;
    if(missing_position) result.kind = Kind::invalid_configuration;
    return result;
  }
  // Preserve the portable predicate, including wider-than-four windows:
  // positions 0/2 and 1/3 match, exactly two distinct signatures over
  // the whole window, and at most two fingerprints.
  auto const& first = from_back(n);
  auto const& second = from_back(n - 1);
  if(first.signature != from_back(n - 2).signature || second.signature != from_back(n - 3).signature) return result;
  std::size_t second_signature_offset = 0, second_fingerprint_offset = 0;
  for(std::size_t offset = n; offset; --offset) {
    auto const& stamp = from_back(offset);
    if(stamp.signature != first.signature) {
      if(!second_signature_offset) second_signature_offset = offset;
      else if(from_back(second_signature_offset).signature != stamp.signature) return result;
    }
    if(stamp.fingerprint != first.fingerprint) {
      if(!second_fingerprint_offset) second_fingerprint_offset = offset;
      else if(from_back(second_fingerprint_offset).fingerprint != stamp.fingerprint) return result;
    }
  }
  if(!second_signature_offset) return result;
  return capture(Kind::oscillation, n);
}
Guard::Guard(Policy policy) noexcept : policy_(policy), capacity_(std::max({policy.repeat, policy.oscillation, std::size_t{2}})) {}
bool Guard::valid() const noexcept { return policy_.repeat >= 1 && policy_.oscillation >= 1; }
Verdict Guard::observe(Observation observation) noexcept {
  if(!valid()) return {Kind::invalid_configuration, false, {}};
  if(observation.stamps.empty()) return {Kind::ok, repeated(std::move(observation.turn)), {}};
  auto& window = turns_.try_emplace(std::move(observation.turn), capacity_).first->second;
  for(auto& stamp : observation.stamps) window.append(std::move(stamp));
  return window.evaluate(policy_);
}
bool Guard::repeated(std::string turn) const noexcept {
  auto it = turns_.find(turn);
  return it != turns_.end() && it->second.last_repeated();
}
void Guard::clear(std::string turn) noexcept { turns_.erase(turn); }
}
