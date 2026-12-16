#pragma once
#define SM_DEF "round_resource_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1 {
// Main-loop-affine value. The Python facade owns the authored request,
// receipt callback and projection resource; this object owns its lifecycle.
// Submission and stream join are immutable evidence, not scheduling cursors.
class RoundResource {
    struct Phase final : jacquard::RoundResourcePhase::Machine<Phase> {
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
    Phase phase_;
    const bool join_required_;
    bool submitted_ = false;
    bool joined_ = false;
    bool applied_cancel_ = false;

  public:
    explicit RoundResource(bool join_required = true) noexcept : join_required_(join_required) {}
    bool begin() noexcept {
        return phase_.dispatch<E::Begin>();
    }
    bool observe_submission() noexcept {
        if (phase_.state() != S::Generating || joined_)
            return false;
        submitted_ = true;
        return true;
    }
    bool join() noexcept {
        if (phase_.state() != S::Generating || joined_)
            return false;
        joined_ = true;
        return true;
    }
    bool complete() noexcept {
        return (!join_required_ || joined_) && phase_.dispatch<E::Complete>();
    }
    bool accept() noexcept {
        return phase_.dispatch<E::Accept>();
    }
    bool close() noexcept {
        bool const applied = phase_.state() == S::Generating && submitted_ && joined_;
        if (!phase_.dispatch<E::Close>())
            return false;
        applied_cancel_ = applied;
        return true;
    }
    bool is_closed() const noexcept {
        return phase_.state() == S::Closed;
    }
    bool applied_cancel() const noexcept {
        return applied_cancel_;
    }
};
}
