#pragma once
#include "lifecycle_lane.hpp"
#include <Python.h>
namespace portal::pal_live {
struct GateWithoutGil {
  PyThreadState* state = PyEval_SaveThread();
  GateWithoutGil() = default;
  GateWithoutGil(GateWithoutGil const&) = delete;
  ~GateWithoutGil() { PyEval_RestoreThread(state); }
};
class ExecutionGate {
  ::pal::native_v1::execution::GateLane lane_;
  using Ticket = ::pal::native_v1::execution::GateTicketNumber;

public:
  explicit ExecutionGate(unsigned capacity) : lane_(capacity) {}
  int status() const noexcept { return static_cast<int>(lane_.status()); }
  ::pal::native_v1::execution::GateSubmission submit(int mode, int fd) { return lane_.submit(static_cast<::pal::native_v1::execution::GateMode>(mode), fd); }
  int release(Ticket ticket) noexcept {
    GateWithoutGil unlock;
    return static_cast<int>(lane_.release(ticket));
  }
  int abandon(Ticket ticket) noexcept {
    GateWithoutGil unlock;
    return static_cast<int>(lane_.abandon(ticket));
  }
  ::pal::native_v1::execution::GateSnapshot snapshot() noexcept {
    GateWithoutGil unlock;
    return lane_.snapshot();
  }
  int close() noexcept {
    GateWithoutGil unlock;
    return static_cast<int>(lane_.close());
  }
};
}
