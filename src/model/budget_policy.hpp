#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "pal_native/static_flow.hpp"
#include <algorithm>

namespace pal::native_v1::model::budget {
inline Tokens remaining(Tokens capacity, Tokens used) noexcept {
    return capacity > used ? capacity - used : 0;
}
inline Tokens tighter(Tokens a, Tokens b) noexcept {
    return a && b ? std::min(a, b) : std::max(a, b);
}
inline Decision priced(Tokens estimate, Tokens target, Tokens threshold, Tokens physical) noexcept {
    bool premium = threshold && estimate > threshold;
    return {Code::ok, estimate, premium ? physical : target, premium};
}
inline Admission admit(AdmissionBasis basis, Tokens estimate, Tokens target,
                       unsigned estimate_high) noexcept {
    return {target != 0 && (estimate_high != 0 || estimate > target), basis};
}
struct MeasuredBudget {
    Reply measured;
    Limits limits;
};
struct BoundedBudget {
    MeasuredBudget input;
    Tokens margin, physical, target;
};
inline BoundedBudget bind_limits(MeasuredBudget input) noexcept {
    auto limits = input.limits;
    auto margin = std::min(limits.safety_margin, std::max<Tokens>(1024, limits.window / 20));
    Tokens physical =
        limits.window
            ? tighter(limits.max_input,
                      std::max<Tokens>(
                          1, remaining(remaining(limits.window, limits.reserved_output), margin)))
            : 0;
    auto target = tighter(tighter(physical, limits.standard), limits.watermark);
    return {input, margin, physical, target};
}
inline Planned choose_count(BoundedBudget bounded) noexcept {
    auto [input, margin, physical, target] = bounded;
    auto [measured, limits] = input;
    auto threshold = limits.compact ? limits.standard : 0;
    // Generation's compact advice has historically exposed the unadjusted
    // target while preflight uses the verified count or conservative bound.
    // Retain both values on the same native policy receipt.
    AdmissionBasis admission{target, limits.reserved_output};
    auto floor = std::max<Tokens>(1, remaining(target, margin));
    auto gap = remaining(floor, measured.estimate);
    // Compare 3 * growth >= gap without overflowing the token domain.
    bool near = target && measured.growth >= gap / 3 + (gap % 3 != 0);
    bool required = measured.native_window && !measured.matched;
    if (limits.verify && limits.counter && (near || required || measured.uncertain))
        return {measured,
                Plan{physical, target, false, required ? CountAction::required : CountAction::probe,
                     CountTerms{physical, target, threshold, margin, measured.estimate,
                                measured.growth, measured.uncertain, required, admission}}};
    if (limits.verify && !limits.counter && limits.standard &&
        (!physical || limits.standard <= physical))
        target = std::min(target, std::max<Tokens>(1, remaining(limits.standard, margin)));
    auto result = priced(measured.estimate, target, threshold, physical);
    return {measured, Plan{physical,
                           result.target,
                           result.premium,
                           CountAction::local,
                           {},
                           admit(admission, result.estimate, result.target, 0)}};
}
inline constexpr auto preflight_policy =
    flux_foundry::make_blueprint<MeasuredBudget, Reply>() | flux_foundry::transform(&bind_limits) |
    flux_foundry::transform(&choose_count) | flux_foundry::end();

template <class Done> struct PlanReceiver {
    using value_type = flux_foundry::result_t<Planned, Reply>;
    Done done;
    void emplace(value_type value) noexcept {
        done(value.has_value() ? transfer::move(value).value()
                               : Planned{transfer::move(value).error(), {}});
    }
};
template <class Done> void plan_budget(Reply measured, Limits limits, Done done) noexcept {
    auto run = flux_foundry::make_fast_runner_view(preflight_policy,
                                                   PlanReceiver<Done>{transfer::move(done)});
    using InputResult = flux_foundry::result_t<MeasuredBudget, Reply>;
    if (!measured)
        run(InputResult{flux_foundry::error_tag, measured});
    else
        run(MeasuredBudget{measured, limits});
}
// This constexpr blueprint has no suspension or dispatch. Its receiver
// lives only for the duration of the call, before any asynchronous I/O.
inline Planned local_plan(Reply measured, Limits limits) noexcept {
    std::optional<Planned> result;
    plan_budget(measured, limits,
                [slot = &result](Planned plan) noexcept { slot->emplace(transfer::move(plan)); });
    if (!result)
        return {{Code::invalid, "native budget plan missing"}, {}};
    return *transfer::move(result);
}
inline CountSettlement settle_provider_count(CountTerms terms, Tokens count) noexcept {
    auto decision = priced(count, terms.target, terms.premium_threshold, terms.physical);
    return {count,
            decision.target,
            decision.premium,
            0,
            {},
            admit(terms.admission, count, decision.target, 0)};
}
inline Decision settle_budget(CountResult result) noexcept {
    auto t = result.terms;
    if (result.provider)
        return priced(*result.provider, t.target, t.premium_threshold, t.physical);
    if (t.required)
        return {Code::invalid};
    if (t.uncertain) {
        Decision bound{Code::ok, t.target, t.target};
        bound.add_to_estimate(1);
        if (!bound.estimate_high)
            bound.estimate = std::max(bound.estimate, t.estimate);
        return bound;
    }
    Decision bound{Code::ok, t.estimate, t.target};
    for (unsigned i = 0; i < 3; ++i)
        bound.add_to_estimate(t.growth);
    bound.add_to_estimate(t.margin);
    return bound;
}
// The count attempt owns the distinction between provider measurement and
// conservative local evidence. Cancellation and required counts never
// produce a successful budget decision from missing provider evidence.
inline std::variant<CountSettlement, Failure> settle_count_failure(CountTerms terms,
                                                                   Failure failure) noexcept {
    if (terms.required || failure.kind == FailureKind::closed)
        return failure;
    auto decision = settle_budget({terms, {}});
    if (decision.code != Code::ok)
        return failure;
    return CountSettlement{
        decision.estimate,
        decision.target,
        decision.premium,
        decision.estimate_high,
        transfer::move(failure),
        admit(terms.admission, decision.estimate, decision.target, decision.estimate_high)};
}

}
