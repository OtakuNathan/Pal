#pragma once
#include "pal_native/model_host_values.hpp"
#include <algorithm>

namespace pal::native_v1::model::budget {
inline Tokens remaining(Tokens capacity, Tokens used) noexcept { return capacity > used ? capacity - used : 0; }
inline Tokens tighter(Tokens a, Tokens b) noexcept { return a && b ? std::min(a, b) : std::max(a, b); }
inline Decision priced(Tokens estimate, Tokens target, Tokens threshold, Tokens physical) noexcept {
  bool premium = threshold && estimate > threshold;
  return {Code::ok, estimate, premium ? physical : target, premium};
}
inline Plan plan_budget(Reply const& measured, Limits limits) noexcept {
  auto margin = std::min(limits.safety_margin, std::max<Tokens>(1024, limits.window / 20));
  Tokens physical = limits.window ? tighter(limits.max_input, std::max<Tokens>(1, remaining(remaining(limits.window, limits.reserved_output), margin))) : 0;
  auto target = tighter(tighter(physical, limits.standard), limits.watermark);
  auto threshold = limits.compact ? limits.standard : 0;
  auto floor = std::max<Tokens>(1, remaining(target, margin));
  auto gap = remaining(floor, measured.estimate);
  // Compare 3 * growth >= gap without overflowing the token domain.
  bool near = target && measured.growth >= gap / 3 + (gap % 3 != 0);
  bool required = measured.native_window && !measured.matched;
  if(limits.verify && limits.counter && (near || required || measured.uncertain))
    return {physical, target, false, required ? CountAction::required : CountAction::probe,
            CountTerms{physical, target, threshold, margin, measured.estimate, measured.growth, measured.uncertain, required}};
  if(limits.verify && !limits.counter && limits.standard && (!physical || limits.standard <= physical))
    target = std::min(target, std::max<Tokens>(1, remaining(limits.standard, margin)));
  auto result = priced(measured.estimate, target, threshold, physical);
  return {physical, result.target, result.premium};
}
inline Decision settle_budget(CountResult result) noexcept {
  auto t = result.terms;
  if(result.provider) return priced(*result.provider, t.target, t.premium_threshold, t.physical);
  if(t.required) return {Code::invalid};
  if(t.uncertain) {
    Decision bound{Code::ok, t.target, t.target};
    bound.add_to_estimate(1);
    if(!bound.estimate_high) bound.estimate = std::max(bound.estimate, t.estimate);
    return bound;
  }
  Decision bound{Code::ok, t.estimate, t.target};
  for(unsigned i = 0; i < 3; ++i) bound.add_to_estimate(t.growth);
  bound.add_to_estimate(t.margin);
  return bound;
}
}
