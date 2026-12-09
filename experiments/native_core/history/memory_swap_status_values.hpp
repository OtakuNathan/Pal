#pragma once
#include <string>
namespace pal::native_v1::memory::l3_inventory {
enum class SwapControl { inspect, pause };
struct SwapStatusQuery {
  std::string job_id;
  SwapControl action = SwapControl::inspect;
  std::string stamp{};
};
struct SwapStatusSnapshot {
  std::string job, generation, provider;
  bool activated, failed;
  bool pause_committed = false;
};
}
