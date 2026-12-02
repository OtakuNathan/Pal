#pragma once
#define SM_DEF "foreground_phase.inc"
#include "jacquard/machine.hpp"
#if __has_include(<flux_foundry/task/task_wrapper.h>)
#include <flux_foundry/task/task_wrapper.h>
#else
#include <task/task_wrapper.h>
#endif
#include <condition_variable>
#include <mutex>
#include <thread>

namespace pal::native_v1 {
// This one-shot startup rendezvous never participates in message admission.
class ForegroundLoop {
  struct Phase final : jacquard::ForegroundPhase::Machine<Phase> {
    struct Rules {
      template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept { return true; }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
  };
  static_assert(Phase::validate_rulebook());
  using E = Phase::Event;
  using S = Phase::State;
  const std::thread::id owner_ = std::this_thread::get_id();
  std::mutex mutex_;
  std::condition_variable changed_;
  Phase phase_;
  flux_foundry::task_wrapper_sbo task_;

public:
  bool grant(flux_foundry::task_wrapper_sbo task) noexcept {
    std::lock_guard lock(mutex_);
    if(owner_ == std::this_thread::get_id() || !task || !phase_.dispatch<E::Grant>()) return false;
    task_ = std::move(task);
    changed_.notify_all();
    return true;
  }
  void withdraw() noexcept {
    std::lock_guard lock(mutex_);
    if(phase_.dispatch<E::Withdraw>()) changed_.notify_all();
  }
  bool drive() noexcept {
    if(owner_ != std::this_thread::get_id()) return false;
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return phase_.state() != S::Waiting; });
    if(phase_.state() == S::Withdrawn) return true;
    if(!phase_.dispatch<E::Take>()) return false;
    auto task = std::move(task_);
    lock.unlock();
    task();
    lock.lock();
    if(!phase_.dispatch<E::Return>()) std::terminate();
    changed_.notify_all();
    return true;
  }
  void join() noexcept {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return phase_.state() == S::Returned; });
  }
};
}
