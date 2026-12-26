#pragma once
#include <uv.h>
namespace pal::native_v1 {
// A local identity check for owners bound to one physical loop. This does
// not schedule work, synchronize access, or make a pooled executor serial.
class ThreadAffinity {
  const uv_thread_t owner_ = uv_thread_self();

public:
  [[nodiscard]] bool here() const noexcept {
    const auto caller = uv_thread_self();
    return uv_thread_equal(&caller, &owner_) != 0;
  }
};
}
