#pragma once
#include "stagnation.hpp"
namespace portal::pal_live {
class TurnStagnation {
  ::pal::native_v1::turn_guard::Guard guard_;

public:
  TurnStagnation(unsigned repeat, unsigned oscillation) noexcept : guard_({repeat, oscillation}) {}
  bool valid() const noexcept { return guard_.valid(); }
  ::pal::native_v1::turn_guard::Verdict observe(::pal::native_v1::turn_guard::Observation input) { return guard_.observe(std::move(input)); }
  ::pal::native_v1::turn_guard::AuthoredVerdict observe_authored(::pal::native_v1::turn_guard::AuthoredObservation input) {
    return guard_.observe_authored(std::move(input));
  }
  bool repeated(std::string turn) const noexcept { return guard_.repeated(std::move(turn)); }
  void clear(std::string turn) noexcept { guard_.clear(std::move(turn)); }
};
}
