#pragma once
#include <string>
namespace pal::native_v1::memory::l3_inventory {
struct SwapStatusQuery {
  std::string job_id;
};
struct SwapStatusSnapshot {
  std::string job, generation, provider;
  bool activated, failed;
};
}
