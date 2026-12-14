#pragma once
#include "pal_native/model_host_values.hpp"
#include "retry_policy.hpp"
#define SM_DEF "generation_call_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "generation_budget_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::generation_call {
struct Machine final : jacquard::ModelGenerationCallPhase::Machine<Machine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Machine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Machine::validate_rulebook());
struct BudgetMachine final : jacquard::ModelGenerationBudgetPhase::Machine<BudgetMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, BudgetMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(BudgetMachine::validate_rulebook());
struct BudgetGate {
    BudgetMachine phase;
    ir::RequestRef measured{};
    budget::RecoveryFactsRef facts{};
    HostNumber carrier{};
    bool unprepared() const noexcept {
        return phase.state() == BudgetMachine::State::Unprepared;
    }
    bool busy() const noexcept {
        return phase.state() == BudgetMachine::State::Counting;
    }
    bool ready(budget::RecoveryFactsRef exact) const noexcept {
        return phase.state() == BudgetMachine::State::Ready && facts && exact == facts;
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
        measured = std::move(request);
        facts = std::move(exact);
        return count ? phase.dispatch<BudgetMachine::Event::Probe>() : verdict(admission);
    }
    bool claim_count(ir::RequestRef exact) noexcept {
        return measured && measured == exact && phase.dispatch<BudgetMachine::Event::StartCount>();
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
    BudgetGate budget{};
    bool root_busy() const noexcept {
        return !std::holds_alternative<std::monostate>(root_effect);
    }
    bool busy() const noexcept {
        return root_busy() || recovery.value != 0 || budget.busy();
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
