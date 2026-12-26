#pragma once
#include "lane_pin.hpp"
namespace pal::native_v1::model {
// Immutable measured facts. Any mutable operations hidden behind a
// recovery binding are restricted to the host FF lane.
template <class T> using HostPin = LanePin<T const>;
}
