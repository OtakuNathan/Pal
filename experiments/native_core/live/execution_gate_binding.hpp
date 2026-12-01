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
  using Mount = ::pal::native_v1::execution::MountNumber;
  using Update = ::pal::native_v1::execution::RegistryUpdate;
  using Worker = ::pal::native_v1::execution::WorkerNumber;
  using Observation = ::pal::native_v1::execution::WorkerObservation;

public:
  explicit ExecutionGate(::pal::native_v1::execution::GateConfiguration config) : lane_(config.capacity, config.worker_capacity) {}
  int status() const noexcept { return static_cast<int>(lane_.status()); }
  ::pal::native_v1::execution::GateSubmission submit(int mode, int fd) { return lane_.submit(static_cast<::pal::native_v1::execution::GateMode>(mode), fd); }
  ::pal::native_v1::execution::GateSubmission submit_bound(int mode, int fd, Mount mount) {
    if(!mount.value) return {::pal::native_v1::execution::GateCode::wrong_mount, {}};
    return lane_.submit(static_cast<::pal::native_v1::execution::GateMode>(mode), fd, mount);
  }
  ::pal::native_v1::execution::MountReceipt prepare_mount() noexcept {
    GateWithoutGil unlock;
    return lane_.prepare_mount();
  }
  ::pal::native_v1::execution::RegistryReceipt publish_registry(Update update) noexcept {
    GateWithoutGil unlock;
    return lane_.publish(std::move(update));
  }
  ::pal::native_v1::execution::RegistryReceipt registry_snapshot() noexcept {
    GateWithoutGil unlock;
    return lane_.registry_snapshot();
  }
  int admit_mount(Mount mount) noexcept {
    GateWithoutGil unlock;
    return static_cast<int>(lane_.admit_mount(mount));
  }
  int activate_private(Mount mount) noexcept {
    GateWithoutGil unlock;
    return static_cast<int>(lane_.activate_private(mount));
  }
  int revoke_mount(Mount mount) noexcept {
    GateWithoutGil unlock;
    return static_cast<int>(lane_.revoke_mount(mount));
  }
  ::pal::native_v1::execution::WorkerOffer prepare_worker(Ticket parent) noexcept {
    GateWithoutGil unlock;
    return lane_.prepare_worker(parent);
  }
  int claim_worker(Worker worker) noexcept {
    GateWithoutGil unlock;
    return static_cast<int>(lane_.claim_worker(worker));
  }
  int cancel_worker(Worker worker) noexcept {
    GateWithoutGil unlock;
    return static_cast<int>(lane_.cancel_worker(worker));
  }
  ::pal::native_v1::execution::WorkerSettlement settle_worker(Worker worker, Observation observation) noexcept {
    GateWithoutGil unlock;
    return lane_.settle_worker(worker, observation);
  }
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
