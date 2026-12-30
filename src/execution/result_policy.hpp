#pragma once
#include "pal_native/tool_effect.hpp"
#include <optional>

namespace pal::native_v1::execution {
using ir::Effect;
enum class EffectKind { none, local_read, local_write, external_read, external_write, control };
enum class Idempotency { idempotent, keyed, non_idempotent };
enum class RetryPolicy { automatic, reconcile_first, never_automatic };
enum class Retry { correct_input, safe, reconcile_first, do_not_retry };
enum class ResultSource {
    returned = 1,
    owner_failure,
    handler_error,
    builtin,
    prevalidated_complete
};
enum class ResultRoute { validate = 1, missing_receipt, failed, rejected, prevalidated };
enum class ResultRuleCode { ok = 0, invalid_policy, invalid_facts };
struct ResultPolicyFacts {
    EffectKind kind;
    Idempotency idempotency;
    RetryPolicy retry_policy;
    bool requires_receipt;
};
struct ResultFacts {
    ResultSource source;
    std::optional<Effect> receipt = std::nullopt;
    bool requested_rejection = false;
    std::optional<Retry> explicit_retry = std::nullopt;
};
// A prepared decision has both output-validation branches. The adapter
// performs the actual authored validator and selects that branch; no policy
// reevaluation and no second crossing are needed on a validation failure.
struct ResultPlan {
    ResultRuleCode code;
    ResultRoute route{};
    Effect effect{};
    Effect validation_failure_effect{};
    Retry failure_retry{};
    bool report_effect = false;
};
template <class E> constexpr bool in_domain(E value, E first, E last) noexcept {
    return static_cast<int>(value) >= static_cast<int>(first) &&
           static_cast<int>(value) <= static_cast<int>(last);
}
class ResultPolicy final {
    const ResultPolicyFacts policy_;
    [[nodiscard]] constexpr bool valid_policy() const noexcept {
        return in_domain(policy_.kind, EffectKind::none, EffectKind::control) &&
               in_domain(policy_.idempotency, Idempotency::idempotent,
                         Idempotency::non_idempotent) &&
               in_domain(policy_.retry_policy, RetryPolicy::automatic,
                         RetryPolicy::never_automatic) &&
               !(policy_.idempotency == Idempotency::non_idempotent &&
                 policy_.retry_policy == RetryPolicy::automatic) &&
               !(policy_.kind == EffectKind::none &&
                 policy_.idempotency != Idempotency::idempotent);
    }
    [[nodiscard]] static constexpr bool valid_facts(ResultFacts facts) noexcept {
        if (!in_domain(facts.source, ResultSource::returned, ResultSource::prevalidated_complete))
            return false;
        if (facts.receipt && !in_domain(*facts.receipt, Effect::none, Effect::unknown))
            return false;
        if (facts.explicit_retry &&
            !in_domain(*facts.explicit_retry, Retry::correct_input, Retry::do_not_retry))
            return false;
        const bool owner_failure = facts.source == ResultSource::owner_failure;
        if (facts.requested_rejection && !owner_failure)
            return false;
        if (facts.explicit_retry && !owner_failure && facts.source != ResultSource::handler_error)
            return false;
        if (facts.source == ResultSource::builtin && facts.receipt)
            return false;
        if (facts.source == ResultSource::prevalidated_complete && !facts.receipt)
            return false;
        return true;
    }
    [[nodiscard]] constexpr Retry retry(Effect effect) const noexcept {
        if (policy_.retry_policy == RetryPolicy::never_automatic)
            return Retry::do_not_retry;
        if (effect == Effect::none || effect == Effect::not_started ||
            effect == Effect::not_applied)
            return Retry::safe;
        if (effect == Effect::unknown) {
            if (policy_.idempotency == Idempotency::non_idempotent ||
                policy_.retry_policy == RetryPolicy::reconcile_first)
                return Retry::reconcile_first;
            return Retry::safe;
        }
        if (policy_.idempotency == Idempotency::non_idempotent && effect == Effect::applied)
            return Retry::do_not_retry;
        return policy_.retry_policy == RetryPolicy::reconcile_first ? Retry::reconcile_first
                                                                    : Retry::safe;
    }
    [[nodiscard]] constexpr ResultPlan plan(ResultRoute route, Effect effect, Effect failure,
                                            std::optional<Retry> authored) const noexcept {
        return {ResultRuleCode::ok,
                route,
                effect,
                failure,
                authored.value_or(retry(failure)),
                (route == ResultRoute::validate || route == ResultRoute::prevalidated) &&
                    effect == Effect::applied && policy_.kind == EffectKind::none};
    }
    [[nodiscard]] constexpr ResultPlan plan(ResultRoute route, Effect effect,
                                            Effect failure) const noexcept {
        return plan(route, effect, failure, {});
    }

  public:
    explicit constexpr ResultPolicy(ResultPolicyFacts facts) noexcept : policy_(facts) {}
    [[nodiscard]] constexpr ResultRuleCode status() const noexcept {
        return valid_policy() ? ResultRuleCode::ok : ResultRuleCode::invalid_policy;
    }
    [[nodiscard]] constexpr ResultPlan decide(ResultFacts facts) const noexcept {
        if (!valid_policy())
            return {ResultRuleCode::invalid_policy};
        if (!valid_facts(facts))
            return {ResultRuleCode::invalid_facts};
        const bool no_effect = policy_.kind == EffectKind::none;
        switch (facts.source) {
        case ResultSource::returned: {
            if (facts.receipt)
                return plan(ResultRoute::validate, *facts.receipt, *facts.receipt);
            if (no_effect)
                return plan(ResultRoute::validate, Effect::none, Effect::none);
            if (policy_.requires_receipt)
                return plan(ResultRoute::missing_receipt, Effect::unknown, Effect::unknown);
            return plan(ResultRoute::validate, Effect::applied, Effect::applied);
        }
        case ResultSource::owner_failure:
        case ResultSource::handler_error: {
            auto outcome = facts.receipt.value_or(no_effect ? Effect::none : Effect::unknown);
            auto route = facts.requested_rejection && outcome == Effect::not_started
                             ? ResultRoute::rejected
                             : ResultRoute::failed;
            return plan(route, outcome, outcome, facts.explicit_retry);
        }
        case ResultSource::builtin:
            return plan(ResultRoute::validate, no_effect ? Effect::none : Effect::applied,
                        no_effect ? Effect::none : Effect::not_applied);
        case ResultSource::prevalidated_complete:
            return plan(ResultRoute::prevalidated, *facts.receipt, *facts.receipt);
        }
        return {ResultRuleCode::invalid_facts};
    }
};
}
