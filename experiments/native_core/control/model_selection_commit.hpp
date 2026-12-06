#pragma once
#include <cstdint>
#include <string>
#define SM_DEF "model_selection_commit_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::control {
struct SelectionCommitMachine final
    : jacquard::ModelSelectionCommitPhase::Machine<SelectionCommitMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, SelectionCommitMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(SelectionCommitMachine::validate_rulebook());

struct SelectionIdentity {
    std::string source, target, level, digest;
    std::uint64_t generation;
};
enum class SelectionEffect : unsigned {
    access_not_applicable,
    access_no_change,
    access_rearmed,
    retired,
    settings_committed,
    published,
    fail
};
enum class SelectionCode : unsigned { ok, invalid, conflict };
struct SelectionConfiguration {
    std::string active, digest;
    std::uint64_t generation;
};
struct SelectionReceipt {
    SelectionCode code;
    bool access_rearmed, transport_retired, settings_committed, published;
};

// The cold storage/access/transport effects remain ports, not model policy.
// Only this value owner can authorize the settings CAS and publication.
class SelectionCommit final {
    using Event = SelectionCommitMachine::Event;
    using State = SelectionCommitMachine::State;
    const SelectionIdentity identity_;
    SelectionCommitMachine phase_;
    bool rearmed_ = false, retired_ = false, committed_ = false;
    const bool valid_;

    SelectionReceipt facts(SelectionCode code) const noexcept {
        return {code, rearmed_, retired_, committed_, phase_.state() == State::Published};
    }

  public:
    explicit SelectionCommit(SelectionIdentity identity)
        : identity_(std::move(identity)),
          valid_(!identity_.target.empty() && !identity_.level.empty() &&
                 !identity_.digest.empty()) {}

    [[nodiscard]] SelectionReceipt settle(SelectionEffect effect) noexcept {
        if (!valid_)
            return facts(SelectionCode::invalid);
        bool ok = false;
        switch (effect) {
        case SelectionEffect::access_not_applicable:
        case SelectionEffect::access_no_change:
        case SelectionEffect::access_rearmed:
            ok = phase_.dispatch<Event::Access>();
            if (ok)
                rearmed_ = effect == SelectionEffect::access_rearmed;
            break;
        case SelectionEffect::retired:
            ok = phase_.dispatch<Event::Retire>();
            if (ok)
                retired_ = true;
            break;
        case SelectionEffect::settings_committed:
            ok = phase_.dispatch<Event::CommitSettings>();
            if (ok)
                committed_ = true;
            break;
        case SelectionEffect::published:
            ok = phase_.dispatch<Event::Publish>();
            break;
        case SelectionEffect::fail:
            ok = phase_.dispatch<Event::Fail>();
            break;
        }
        return facts(ok ? SelectionCode::ok : SelectionCode::invalid);
    }

    // No database write may be authorized before access and retirement have
    // settled and the exact selection/configuration snapshot still matches.
    [[nodiscard]] SelectionReceipt authorize(SelectionConfiguration actual) noexcept {
        if (!valid_ || phase_.state() != State::TransportRetired)
            return facts(SelectionCode::invalid);
        if (actual.active != identity_.source || actual.digest != identity_.digest ||
            actual.generation != identity_.generation)
            return facts(SelectionCode::conflict);
        return facts(phase_.dispatch<Event::AuthorizeSettings>() ? SelectionCode::ok
                                                                 : SelectionCode::invalid);
    }
};
// Detached history/budget facts from the native owners; no history
// materialization or provider-specific rules belong in the control planner.
struct SwitchAdviceInput {
    std::string source_model, target_model;
    bool source_present, handoff, incompatible, budget_requires_compact;
    std::uint64_t target_budget, fixed_tokens, reserved_output;
};
struct SwitchAdviceReceipt {
    bool fixed_fits, compact_required;
    std::uint64_t history_budget, reserved_output;
};
inline SwitchAdviceReceipt switch_advice(SwitchAdviceInput input) noexcept {
    auto fixed = input.fixed_tokens == 0 ? 1 : input.fixed_tokens;
    if (input.target_budget && fixed >= input.target_budget)
        return {false, false, 0, input.reserved_output};
    bool cross = input.source_present && input.source_model != input.target_model && input.handoff;
    return {true, cross || input.incompatible || input.budget_requires_compact,
            input.target_budget ? input.target_budget - fixed : 0, input.reserved_output};
}
}
