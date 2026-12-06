#pragma once
#define SM_DEF "foreground_phase.inc"
#include "jacquard/machine.hpp"
#if __has_include(<flux_foundry/task/task_wrapper.h>)
#include <flux_foundry/task/task_wrapper.h>
#else
#include <task/task_wrapper.h>
#endif
#include <atomic>
#include <thread>

namespace pal::native_v1 {
// This one-shot startup rendezvous never participates in message admission.
class ForegroundLoop {
    struct Phase final : jacquard::ForegroundPhase::Machine<Phase> {
        struct Rules {
            template <State F, Event E, State T>
            constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
                return true;
            }
        };
        using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
    };
    static_assert(Phase::validate_rulebook());
    using E = Phase::Event;
    using S = Phase::State;
    const std::thread::id owner_ = std::this_thread::get_id();
    // The producer claims the single handoff credit; only the foreground
    // owner applies generated lifecycle transitions. The FF task itself
    // moves through a release/acquire publication, never shared mutation.
    std::atomic<bool> claimed_{false}, ready_{false}, returned_{false};
    Phase phase_;
    flux_foundry::task_wrapper_sbo task_;
    void publish() noexcept {
        ready_.store(true, std::memory_order_release);
        ready_.notify_all();
    }

  public:
    bool grant(flux_foundry::task_wrapper_sbo task) noexcept {
        if (owner_ == std::this_thread::get_id() || !task ||
            claimed_.exchange(true, std::memory_order_acq_rel))
            return false;
        task_ = std::move(task);
        publish();
        return true;
    }
    void withdraw() noexcept {
        if (!claimed_.exchange(true, std::memory_order_acq_rel))
            publish();
    }
    bool drive() noexcept {
        if (owner_ != std::this_thread::get_id())
            return false;
        // The process owner has no libuv executor before this one-shot
        // rendezvous. This is a cold startup wait, not a running owner wait.
        ready_.wait(false, std::memory_order_acquire);
        if (phase_.state() == S::Withdrawn)
            return true;
        if (phase_.state() != S::Waiting)
            return false;
        if (!task_)
            return phase_.dispatch<E::Withdraw>();
        if (!phase_.dispatch<E::Grant>() || !phase_.dispatch<E::Take>())
            std::terminate();
        auto task = std::move(task_);
        task();
        if (!phase_.dispatch<E::Return>())
            std::terminate();
        returned_.store(true, std::memory_order_release);
        returned_.notify_all();
        return true;
    }
    void join() noexcept {
        returned_.wait(false, std::memory_order_acquire);
    }
};
}
