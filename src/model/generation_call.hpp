#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "retry_policy.hpp"
#if __has_include(<flux_foundry/memory/inplace_t.h>)
#include <flux_foundry/memory/inplace_t.h>
#else
#include <memory/inplace_t.h>
#endif
#define SM_DEF "generation_call_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "generation_budget_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::generation_call {
struct Machine final : jacquard::ModelGenerationCallPhase::Machine<Machine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(Machine::validate_rulebook());
struct BudgetMachine final : jacquard::ModelGenerationBudgetPhase::Machine<BudgetMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(BudgetMachine::validate_rulebook());
struct BudgetGate {
    BudgetMachine phase;
    struct Measurement {
        ir::RequestRef request;
        budget::RecoveryFactsRef facts;
    };
    std::optional<Measurement> measured;
    HostNumber carrier{};
    bool unprepared() const noexcept {
        return phase.state() == BudgetMachine::State::Unprepared;
    }
    bool busy() const noexcept {
        return phase.state() == BudgetMachine::State::Counting;
    }
    bool ready(budget::RecoveryFactsRef exact) const noexcept {
        return phase.state() == BudgetMachine::State::Ready && measured && exact == measured->facts;
    }
    bool verdict(std::optional<budget::Admission> admission) noexcept {
        using E = BudgetMachine::Event;
        if (!admission)
            return phase.dispatch<E::Refuse>();
        return admission->compact_required ? phase.dispatch<E::OverBudget>()
                                           : phase.dispatch<E::Fits>();
    }
    bool prepare(ir::RequestRef request, budget::RecoveryFactsRef exact, bool count,
                 std::optional<budget::Admission> admission) noexcept {
        if (!unprepared() || !request || !exact)
            return false;
        measured.emplace(Measurement{transfer::move(request), transfer::move(exact)});
        return count ? phase.dispatch<BudgetMachine::Event::Probe>() : verdict(admission);
    }
    bool claim_count(ir::RequestRef exact) noexcept {
        return measured && measured->request == exact &&
               phase.dispatch<BudgetMachine::Event::StartCount>();
    }
};
struct OpeningCredit {};
using RootEffect = std::variant<std::monostate, OpeningCredit, HostNumber>;
struct Call {
    Machine phase;
    std::string endpoint;
    std::uint64_t generation;
    bool permit_refresh, requires_vision;
    RootEffect root_effect{};
    HostNumber recovery{};
    flux_foundry::inplace_t<BudgetGate> budget{BudgetGate{}};
    bool root_busy() const noexcept {
        return !std::holds_alternative<std::monostate>(root_effect);
    }
    bool busy() const noexcept {
        return root_busy() || recovery.value != 0 || budget.get().busy();
    }
    bool preparing() const noexcept {
        return phase.state() == Machine::State::Active || phase.state() == Machine::State::Resumed;
    }
    bool invoking() const noexcept {
        return phase.state() == Machine::State::Invoking ||
               phase.state() == Machine::State::ResumedInvoking;
    }
    bool can_refresh() const noexcept {
        return permit_refresh && phase.state() == Machine::State::Active;
    }
};
}
