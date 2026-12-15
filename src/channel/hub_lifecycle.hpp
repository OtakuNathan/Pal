#pragma once
#include <cstdint>
#include <limits>
#include <optional>
#include <thread>
#define SM_DEF "hub_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "hub_publication_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::channel {
using HubPhase = jacquard::ChannelHubPhase;
using HubState = HubPhase::State;
using HubAction = HubPhase::Event;
struct HubSnapshot {
    HubState state = HubState::Absent;
    bool physical = false, transport = false, published = false, intent = false;
    bool operator==(HubSnapshot const&) const = default;
};
enum class HubCode {
    ok,
    invalid_snapshot,
    illegal_transition,
    busy,
    stale,
    unavailable,
    foreign_owner
};
struct HubReceipt {
    HubCode code = HubCode::ok;
    HubSnapshot value{};
    std::uint64_t ticket = 0, epoch = 0;
};
struct HubReduce {
    HubSnapshot snapshot;
    HubAction action;
    bool buffer_empty;
};
struct HubPrepare {
    HubAction action;
    bool buffer_empty;
};
struct HubSettle {
    std::uint64_t ticket;
    bool buffer_empty;
};

inline bool valid(HubSnapshot snapshot, bool empty) noexcept {
    using S = HubState;
    auto state = snapshot.state;
    if (static_cast<unsigned>(state) > static_cast<unsigned>(S::Removing))
        return false;
    if (state == S::Absent)
        return snapshot == HubSnapshot{} && empty;
    if (state == S::Removing)
        return !snapshot.physical && !snapshot.transport && !snapshot.published && !snapshot.intent;
    if (!snapshot.physical)
        return false;
    if (snapshot.transport && (state == S::Discovered || state == S::Detached))
        return false;
    if (!snapshot.transport && (state == S::Attached || state == S::Draining))
        return false;
    if (snapshot.published && (state != S::Attached || !snapshot.transport))
        return false;
    if (state == S::Attached) {
        if (empty && snapshot.published != snapshot.intent)
            return false;
        if (snapshot.published && !snapshot.intent)
            return false;
    }
    return true;
}
inline std::optional<HubState> target(HubState state, HubAction action) noexcept {
    // Jacquard is the sole topology authority. A snapshot reducer is needed
    // for candidate validation and detached parity; there is no second table.
    auto edges = HubPhase::edges();
    for (std::size_t i = 0; i < HubPhase::kNumEdges; ++i)
        if (edges[i].from == state && edges[i].event == action)
            return edges[i].to;
    return {};
}
inline HubReceipt reduce_hub(HubReduce input) noexcept {
    using E = HubAction;
    using S = HubState;
    auto before = input.snapshot;
    if (!valid(before, input.buffer_empty))
        return {HubCode::invalid_snapshot, before};
    auto next = target(before.state, input.action);
    if (!next)
        return {HubCode::illegal_transition, before};
    auto after = before;
    after.state = *next;
    auto illegal = [&] { return HubReceipt{HubCode::illegal_transition, before}; };
    // These are resource/payload guards and effects, not a second topology.
    switch (input.action) {
    case E::Discover:
        after.physical = true;
        break;
    case E::RequestPublish:
        after.published = before.state == S::Attached && before.transport && input.buffer_empty;
        after.intent = true;
        break;
    case E::Withdraw:
        after.published = after.intent = false;
        break;
    case E::BeginTransition:
        after.published = false;
        after.intent = before.published || before.intent;
        break;
    case E::RegisterTransport:
        after.transport = true;
        break;
    case E::BeginDrain:
        if (!before.transport)
            return illegal();
        break;
    case E::DrainComplete:
        if (!before.transport || !input.buffer_empty)
            return illegal();
        after.published = before.intent;
        break;
    case E::TransitionFailed:
        after.published = after.intent = false;
        break;
    case E::DetachComplete:
    case E::TransportRemoved:
        after.transport = after.published = after.intent = false;
        break;
    case E::RollbackTransport:
        if (!before.transport)
            return illegal();
        after.published = false;
        break;
    case E::BeginRemove:
        if (before.transport || before.published || before.intent)
            return illegal();
        after.physical = false;
        break;
    case E::RemoveComplete:
        if (!input.buffer_empty)
            return illegal();
        break;
    case E::COUNT:
        return illegal();
    }
    if (!valid(after, input.buffer_empty))
        return {HubCode::invalid_snapshot, before};
    return {HubCode::ok, after};
}

struct HubPublicationMachine final
    : jacquard::ChannelHubPublicationPhase::Machine<HubPublicationMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, HubPublicationMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(HubPublicationMachine::validate_rulebook());

class HubOwner final {
    using P = HubPublicationMachine;
    const std::thread::id owner_ = std::this_thread::get_id();
    P publication_;
    HubSnapshot committed_;
    std::uint64_t epoch_ = 0;
    struct Candidate {
        HubSnapshot value;
        std::uint64_t ticket, epoch;
    };
    std::optional<Candidate> candidate_;
    std::uint64_t next_ = 1;
    bool on_owner() const noexcept {
        return owner_ == std::this_thread::get_id();
    }

    HubReceipt settle(HubSettle input, bool commit) noexcept {
        if (!on_owner())
            return {HubCode::foreign_owner};
        if (publication_.state() != P::State::Pending || !candidate_ ||
            input.ticket != candidate_->ticket)
            return {HubCode::stale, committed_};
        auto accepted = commit ? candidate_->value : committed_;
        if (!commit && !valid(accepted, input.buffer_empty))
            return {HubCode::invalid_snapshot, committed_};
        if (!(commit ? publication_.dispatch<P::Event::Commit>()
                     : publication_.dispatch<P::Event::Abort>()))
            return {HubCode::unavailable, committed_};
        committed_ = accepted;
        if (commit)
            epoch_ = candidate_->epoch;
        candidate_.reset();
        return {HubCode::ok, committed_, 0, epoch_};
    }

  public:
    HubOwner() = default;
    HubOwner(HubOwner const&) = delete;
    HubOwner& operator=(HubOwner const&) = delete;
    [[nodiscard]] HubReceipt read() const noexcept {
        if (!on_owner())
            return {HubCode::foreign_owner};
        return candidate_ ? HubReceipt{HubCode::ok, candidate_->value, candidate_->ticket, epoch_}
                          : HubReceipt{HubCode::ok, committed_, 0, epoch_};
    }
    [[nodiscard]] HubReceipt prepare(HubPrepare input) noexcept {
        if (!on_owner())
            return {HubCode::foreign_owner};
        if (publication_.state() != P::State::Idle || candidate_)
            return {HubCode::busy, committed_};
        if (!next_)
            return {HubCode::unavailable, committed_};
        auto result = reduce_hub({committed_, input.action, input.buffer_empty});
        if (result.code != HubCode::ok)
            return result;
        auto candidate_epoch = epoch_;
        if (input.action == HubAction::BeginTransition &&
            committed_.state != HubState::Transitioning) {
            if (candidate_epoch == std::numeric_limits<std::uint64_t>::max())
                return {HubCode::unavailable, committed_};
            ++candidate_epoch;
        }
        if (!publication_.dispatch<P::Event::Prepare>())
            return {HubCode::unavailable, committed_};
        candidate_.emplace(Candidate{result.value, next_++, candidate_epoch});
        result.ticket = candidate_->ticket;
        result.epoch = epoch_;
        return result;
    }
    [[nodiscard]] HubReceipt commit(HubSettle input) noexcept {
        return settle(input, true);
    }
    [[nodiscard]] HubReceipt abort(HubSettle input) noexcept {
        return settle(input, false);
    }
};
}
