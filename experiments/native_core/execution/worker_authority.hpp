#pragma once
#include "lifecycle_gate.hpp"
#define SM_DEF "worker_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution {
struct WorkerNumber {
    std::uint64_t value = 0;
};
enum class WorkerObservation : int {
    returned = 1,
    raised = 2,
    skipped = 3,
    executor_cancelled = 4,
    submission_failed = 5,
    claim_failed = 6
};
struct WorkerOffer {
    GateCode code;
    WorkerNumber worker;
};
struct WorkerSettlement {
    GateCode code;
    WorkerObservation observation{};
    bool cancelled = false;
};
struct WorkerMachine final : jacquard::ExecutionWorkerPhase::Machine<WorkerMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, WorkerMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(WorkerMachine::validate_rulebook());

// The native owner decides start/cancel/settle; the compatibility executor
// remains the only source of evidence that its Python callback has exited.
// A live worker pins its exact parent lease until that evidence is accepted.
class WorkerAuthority final {
    using State = WorkerMachine::State;
    using Event = WorkerMachine::Event;
    struct Entry {
        GateTicketNumber parent;
        WorkerMachine phase;
    };
    std::map<std::uint64_t, Entry> workers_;
    std::uint64_t next_ = 1;

  public:
    [[nodiscard]] std::size_t size() const noexcept {
        return workers_.size();
    }
    [[nodiscard]] WorkerOffer prepare(GateAuthority& gate, GateTicketNumber parent) {
        if (!next_)
            return {GateCode::unavailable, {}};
        auto id = next_++;
        auto [it, inserted] = workers_.try_emplace(id, Entry{parent, {}});
        if (!inserted)
            return {GateCode::wrong_worker, {}};
        if (parent.value) {
            auto code = gate.attach_worker(parent);
            if (code != GateCode::ok) {
                workers_.erase(it);
                return {code, {}};
            }
        }
        return {GateCode::ok, {id}};
    }
    [[nodiscard]] GateCode claim(WorkerNumber id) noexcept {
        auto found = workers_.find(id.value);
        if (found == workers_.end())
            return GateCode::wrong_worker;
        auto& phase = found->second.phase;
        if (phase.state() == State::CancelledQueued)
            return GateCode::cancelled;
        return phase.dispatch<Event::Claim>() ? GateCode::ok : GateCode::wrong_phase;
    }
    [[nodiscard]] GateCode cancel(WorkerNumber id) noexcept {
        auto found = workers_.find(id.value);
        if (found == workers_.end())
            return GateCode::wrong_worker;
        auto& phase = found->second.phase;
        if (phase.state() == State::CancelledQueued || phase.state() == State::Cancelling)
            return GateCode::ok;
        return phase.dispatch<Event::Cancel>() ? GateCode::ok : GateCode::wrong_phase;
    }
    [[nodiscard]] WorkerSettlement settle(GateAuthority& gate, WorkerNumber id,
                                          WorkerObservation observation) noexcept {
        auto found = workers_.find(id.value);
        if (found == workers_.end())
            return {GateCode::wrong_worker};
        auto candidate = found->second.phase;
        auto state = candidate.state();
        bool started;
        switch (observation) {
        case WorkerObservation::returned:
        case WorkerObservation::raised:
            started = true;
            break;
        case WorkerObservation::skipped:
            if (state != State::CancelledQueued)
                return {GateCode::wrong_phase};
            started = false;
            break;
        case WorkerObservation::executor_cancelled:
        case WorkerObservation::submission_failed:
        case WorkerObservation::claim_failed:
            started = false;
            break;
        default:
            return {GateCode::invalid};
        }
        auto accepted = started ? candidate.dispatch<Event::SettleStarted>()
                                : candidate.dispatch<Event::SettleUnstarted>();
        if (!accepted)
            return {GateCode::wrong_phase};
        if (found->second.parent.value) {
            auto code = gate.detach_worker(found->second.parent);
            if (code != GateCode::ok)
                return {code};
        }
        bool cancelled = state == State::CancelledQueued || state == State::Cancelling;
        workers_.erase(found);
        return {GateCode::ok, observation, cancelled};
    }
};
}
