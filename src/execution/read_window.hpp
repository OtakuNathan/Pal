#pragma once
#include "result_policy.hpp"
#include <bitset>
#include <cstddef>
#include <optional>
#include <span>
#define SM_DEF "read_window_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution::read_window {
struct Phase final : jacquard::ReadWindowPhase::Machine<Phase> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Phase::validate_rulebook());
enum class Isolation { exclusive, detached };
struct Candidate {
    EffectKind effect = EffectKind::control;
    Isolation isolation = Isolation::exclusive;
};
enum class Outcome { failed, success };
enum class Delivery { rejected, committed };
enum class Receipt { invalid, stored, joined, discarded };
enum class Settlement { invalid, discarded, failure_committed, success_committed };
struct Claim {
    std::size_t index;
    Outcome outcome;
};
// One instance per owner-local batch. Workers return to the owner before receive().
// The owner retains payloads by slot and delivers each claimed result once.
class Window {
    static constexpr std::size_t capacity = 8;
    using S = Phase::State;
    using E = Phase::Event;
    Phase phase_;
    std::bitset<capacity> received_, good_;
    std::size_t width_, cursor_ = 0;

  public:
    class Plan {
        friend class Window;
        std::size_t size_;
        explicit Plan(std::size_t n) noexcept : size_(n) {}

      public:
        std::size_t size() const noexcept {
            return size_;
        }
    };
    // Call again after each effect barrier with freshly resolved target metadata.
    static std::optional<Plan> plan(std::span<const Candidate> pending) noexcept {
        std::size_t n = 0;
        for (auto item : pending) {
            if (n == capacity || item.isolation != Isolation::detached)
                break;
            if (item.effect != EffectKind::none && item.effect != EffectKind::local_read &&
                item.effect != EffectKind::external_read)
                break;
            ++n;
        }
        if (!n)
            return {};
        return Plan(n);
    }
    explicit Window(Plan p) noexcept : width_(p.size()) {}
    Window(Window const&) = delete;
    Window& operator=(Window const&) = delete;
    [[nodiscard]] bool stop() noexcept {
        return phase_.state() == S::Collecting && phase_.dispatch<E::Stop>();
    }
    [[nodiscard]] Receipt receive(std::size_t slot, Outcome outcome) noexcept {
        if (outcome != Outcome::failed && outcome != Outcome::success)
            return Receipt::invalid;
        if (slot >= width_ || received_[slot] ||
            (phase_.state() != S::Collecting && phase_.state() != S::Draining))
            return Receipt::invalid;
        auto last = received_.count() + 1 == width_;
        if (!(last ? phase_.dispatch<E::Join>() : phase_.dispatch<E::Receive>()))
            return Receipt::invalid;
        received_.set(slot);
        good_.set(slot, outcome == Outcome::success);
        if (!last)
            return Receipt::stored;
        return discarded() ? Receipt::discarded : Receipt::joined;
    }
    [[nodiscard]] std::optional<Claim> claim() noexcept {
        if (phase_.state() != S::Ready || !phase_.dispatch<E::Claim>())
            return {};
        return Claim{cursor_, good_[cursor_] ? Outcome::success : Outcome::failed};
    }
    [[nodiscard]] Settlement settle(std::size_t slot, Delivery delivery) noexcept {
        if (phase_.state() != S::Publishing || slot != cursor_)
            return Settlement::invalid;
        if (delivery == Delivery::rejected)
            return phase_.dispatch<E::Reject>() ? Settlement::discarded : Settlement::invalid;
        if (delivery != Delivery::committed ||
            !(cursor_ + 1 == width_ ? phase_.dispatch<E::Finish>() : phase_.dispatch<E::Advance>()))
            return Settlement::invalid;
        ++cursor_;
        return good_[slot] ? Settlement::success_committed : Settlement::failure_committed;
    }
    [[nodiscard]] bool discarded() const noexcept {
        return phase_.state() == S::Discarded;
    }
    [[nodiscard]] bool settled() const noexcept {
        return phase_.state() == S::Settled;
    }
};
}
