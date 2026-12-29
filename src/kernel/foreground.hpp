#pragma once
#define SM_DEF "foreground_phase.inc"
#include "jacquard/machine.hpp"
#if __has_include(<flux_foundry/task/task_wrapper.h>)
#include <flux_foundry/task/task_wrapper.h>
#else
#include <task/task_wrapper.h>
#endif
#include <latch>
#include <optional>
#include "pal_native/thread_affinity.hpp"
#include "pal_native/transfer.hpp"
#include "../detail/notification.hpp"
#if __has_include(<flux_foundry/memory/lite_ptr.h>)
#include <flux_foundry/memory/lite_ptr.h>
#else
#include <memory/lite_ptr.h>
#endif

namespace pal::native_v1 {
// This one-shot startup rendezvous never participates in message admission.
class ForegroundLoop {
    struct Phase final : jacquard::ForegroundPhase::Machine<Phase> {
        using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
    };
    static_assert(Phase::validate_rulebook());
    using E = Phase::Event;
    using S = Phase::State;
    ThreadAffinity owner_;
    // The producer claims the single handoff credit; only the foreground
    // owner applies generated lifecycle transitions. The FF task itself
    // moves through a release/acquire publication, never shared mutation.
    detail::Notification claimed_;
    std::latch ready_{1}, returned_{1};
    Phase phase_;
    std::optional<flux_foundry::task_wrapper_sbo> task_;
    void publish() noexcept {
        ready_.count_down();
    }

  public:
    bool grant(flux_foundry::task_wrapper_sbo task) noexcept {
        if (owner_.here() || !task || !claimed_.try_notify())
            return false;
        task_.emplace(transfer::move(task));
        publish();
        return true;
    }
    void withdraw() noexcept {
        if (claimed_.try_notify())
            publish();
    }
    bool drive() noexcept {
        if (!owner_.here())
            return false;
        // The process owner has no libuv executor before this one-shot
        // rendezvous. This is a cold startup wait, not a running owner wait.
        ready_.wait();
        if (phase_.state() == S::Withdrawn)
            return true;
        if (phase_.state() != S::Waiting)
            return false;
        if (!task_)
            return phase_.dispatch<E::Withdraw>();
        if (!phase_.dispatch<E::Grant>() || !phase_.dispatch<E::Take>())
            std::terminate();
        auto task = *std::exchange(task_, {});
        task();
        if (!phase_.dispatch<E::Return>())
            std::terminate();
        returned_.count_down();
        return true;
    }
    void join() noexcept {
        returned_.wait();
    }
};

// The foreground driver and resident join independently. Only the
// one-shot start and return rendezvous can be held past construction.
class ForegroundPin {
    flux_foundry::lite_ptr<ForegroundLoop> pin_;

  public:
    ForegroundPin() noexcept = default;
    explicit ForegroundPin(std::in_place_t) : pin_(flux_foundry::in_place) {}
    explicit operator bool() const noexcept {
        return bool(pin_);
    }
    ForegroundLoop* operator->() const noexcept {
        return pin_.get();
    }
};
}
