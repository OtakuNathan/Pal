#pragma once
#include "../include/pal_native/transfer.hpp"
#include "budget_book.hpp"
#include "budget_policy.hpp"
#include "recovery_request.hpp"
#define SM_DEF "recovery_budget_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::budget {
struct RecoveryPlan {
    RecoveryFactsRef facts;
    Planned plan;
};

inline ir::Result<RecoveryFactsRef> recovery_facts(RecoveryFactsRef basis,
                                                   ir::MessageBatch suffix) {
    if (!basis)
        return schema("missing native recovery measurement");
    if (!suffix || suffix->empty())
        return basis;
    auto segment = segment_facts(ir::MessageRange(suffix));
    if (std::holds_alternative<ir::Error>(segment))
        return std::get<ir::Error>(transfer::move(segment));
    auto next = *basis.get();
    if (auto error = next.sequence.append(std::get<Segment>(transfer::move(segment))))
        return *error;
    return RecoveryFactsRef::make(transfer::move(next));
}
inline ir::Result<RecoveryPlan> recovery_plan(RecoveryFactsRef basis, ir::MessageBatch suffix,
                                              Limits limits) {
    auto measured_facts = recovery_facts(transfer::move(basis), transfer::move(suffix));
    if (std::holds_alternative<ir::Error>(measured_facts))
        return std::get<ir::Error>(transfer::move(measured_facts));
    auto facts = std::get<RecoveryFactsRef>(transfer::move(measured_facts));
    auto tail = measure_tail(&facts->sequence, facts->start);
    if (std::holds_alternative<ir::Error>(tail))
        return std::get<ir::Error>(transfer::move(tail));
    auto size = std::get<Size>(tail);
    if (sum(&size, facts->surface))
        return limit();
    auto tokens =
        token_count(size, facts->start < facts->sequence.count || facts->surface_nonempty);
    if (std::holds_alternative<ir::Error>(tokens))
        return std::get<ir::Error>(transfer::move(tokens));
    auto growth = std::get<Tokens>(tokens);
    auto estimate = growth;
    if (!add(&estimate, facts->baseline))
        return limit();
    Reply measured{Code::ok,
                   {},
                   estimate,
                   growth,
                   facts->baseline,
                   facts->matched,
                   size.image,
                   native_window(&facts->sequence),
                   0};
    std::optional<Planned> result;
    plan_budget(measured, limits, [receiver = &result](Planned value) noexcept {
        receiver->emplace(transfer::move(value));
    });
    if (!result)
        return schema("native recovery budget decision missing");
    return RecoveryPlan{transfer::move(facts), *transfer::move(result)};
}
}

namespace pal::native_v1::model::recovery {
struct BudgetMachine final : jacquard::ModelRecoveryBudgetPhase::Machine<BudgetMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(BudgetMachine::validate_rulebook());

// One pending native semantic candidate; no second policy decision can
// authorize its consumption. Counts are receipts from a physical carrier,
// or an explicit local refusal, not values supplied by the application.
class BudgetAttempt final {
  public:
    using State = BudgetMachine::State;

  private:
    using Event = BudgetMachine::Event;
    BudgetMachine phase_;
    std::uint64_t ticket_, attempt_, upper_;
    ir::ResponseRef previous_;
    Candidate candidate_;
    budget::RecoveryPlan plan_;
    std::optional<budget::Tokens> reported_;
    std::optional<Failure> count_failure_;
    std::optional<BudgetResult> settled_;

    template <Event E> void advance() noexcept {
        if (!phase_.dispatch<E>())
            std::terminate();
    }
    static bool allowed(budget::Decision value) noexcept {
        return value.code == budget::Code::ok &&
               (!value.target || (!value.estimate_high && value.estimate <= value.target));
    }
    BudgetReceipt receipt(budget::Decision value, BudgetSource source) const noexcept {
        BudgetReceipt result{ticket_,      allowed(value),      value.estimate,
                             value.target, value.estimate_high, value.premium,
                             source};
        if (candidate_.appended && !candidate_.appended->empty())
            result.instruction_id.assign(candidate_.appended->back().message_id);
        return result;
    }

  public:
    BudgetAttempt(std::uint64_t ticket, std::uint64_t attempt, std::uint64_t upper,
                  ir::ResponseRef previous, Candidate candidate, budget::RecoveryPlan plan)
        : ticket_(ticket), attempt_(attempt), upper_(upper), previous_(transfer::move(previous)),
          candidate_(transfer::move(candidate)), plan_(transfer::move(plan)) {
        if (!plan_.plan.measured) {
            settled_.emplace(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                          "native recovery measurement refused"));
            advance<Event::LocalRefused>();
        } else if (plan_.plan.policy.count != budget::CountAction::local) {
            advance<Event::NeedCount>();
        } else {
            budget::Decision value{budget::Code::ok, plan_.plan.measured.estimate,
                                   plan_.plan.policy.target, plan_.plan.policy.premium};
            auto result = receipt(value, BudgetSource::local);
            settled_.emplace(result);
            if (result.admitted)
                advance<Event::LocalAllowed>();
            else
                advance<Event::LocalRefused>();
        }
    }
    State state() const noexcept {
        return phase_.state();
    }
    std::uint64_t ticket() const noexcept {
        return ticket_;
    }
    bool terminal() const noexcept {
        return state() == State::Refused || state() == State::Consumed;
    }
    ir::RequestRef request() const noexcept {
        return candidate_.request;
    }
    budget::RecoveryFactsRef facts() const noexcept {
        return plan_.facts;
    }
    std::optional<budget::CountTerms> terms() const noexcept {
        return state() == State::Counting ? plan_.plan.policy.terms : std::nullopt;
    }
    bool report(std::uint64_t ticket, budget::Tokens count) noexcept {
        if (ticket != ticket_ || state() != State::Counting || reported_ || count_failure_)
            return false;
        reported_.emplace(count);
        return true;
    }
    bool failed(std::uint64_t ticket, Failure value) {
        if (ticket != ticket_ || state() != State::Counting || reported_ || count_failure_)
            return false;
        count_failure_.emplace(transfer::move(value));
        return true;
    }
    bool joined(std::uint64_t ticket) noexcept {
        if (ticket != ticket_ || state() != State::Counting)
            return false;
        advance<Event::CountJoined>();
        return true;
    }
    BudgetResult settle(std::uint64_t ticket, bool cancelled) {
        if (ticket != ticket_)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "stale native recovery budget ticket");
        if (settled_)
            return *settled_;
        if (state() != State::Joined || !plan_.plan.policy.terms)
            return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                "native recovery count not physically joined");
        if (cancelled) {
            settled_.emplace(host_failure(FailureKind::closed, Extent::not_submitted,
                                          "native recovery budget cancelled"));
            advance<Event::CountRefused>();
        } else {
            auto decision = budget::settle_budget({*plan_.plan.policy.terms, reported_});
            if (decision.code != budget::Code::ok) {
                settled_.emplace(
                    count_failure_
                        ? BudgetResult(*count_failure_)
                        : BudgetResult(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                    "required native recovery count unavailable")));
                advance<Event::CountRefused>();
            } else {
                auto result = receipt(decision, reported_ ? BudgetSource::provider
                                                          : BudgetSource::conservative);
                if (!reported_ && count_failure_)
                    result.count_failure.emplace(*count_failure_);
                settled_.emplace(result);
                if (result.admitted)
                    advance<Event::CountAllowed>();
                else
                    advance<Event::CountRefused>();
            }
        }
        return *settled_;
    }
    BudgetResult settle(std::uint64_t ticket) {
        return settle(ticket, false);
    }

    bool matches(std::uint64_t submit, std::uint64_t attempt, std::uint64_t upper,
                 ir::ResponseRef previous) const noexcept {
        return state() == State::Ready && ticket_ != std::numeric_limits<std::uint64_t>::max() &&
               submit == ticket_ + 1 && attempt == attempt_ && upper == upper_ &&
               previous == previous_;
    }
    std::optional<Candidate> consume(std::uint64_t submit, std::uint64_t attempt,
                                     std::uint64_t upper, ir::ResponseRef previous) {
        if (!matches(submit, attempt, upper, transfer::move(previous)))
            return {};
        advance<Event::Consume>();
        return candidate_;
    }
};
}
