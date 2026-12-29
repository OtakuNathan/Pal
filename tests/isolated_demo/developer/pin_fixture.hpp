#pragma once
#include "pal_native/lane_pin.hpp"
namespace pin_fixture {
struct Payload;
using Pin = pal::native_v1::LanePin<Payload>;
using Counter = flux_foundry::lite_ptr<int>;
Pin create(Counter count) noexcept;
}
