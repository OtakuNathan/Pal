#include "result_policy.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native result policy driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution;
void check(bool value) {
    if (!value) {
        std::cerr << "native result policy contract failed\n";
        std::abort();
    }
}
constexpr ResultPolicy irreversible({EffectKind::local_write, Idempotency::non_idempotent,
                                     RetryPolicy::reconcile_first, true});
static_assert(irreversible.decide({ResultSource::returned, Effect::applied}).failure_retry ==
              Retry::do_not_retry);
static_assert(irreversible.decide({ResultSource::returned, {}}).route ==
              ResultRoute::missing_receipt);
static_assert(irreversible.decide({ResultSource::handler_error, {}}).effect == Effect::unknown);
static_assert(irreversible.decide({ResultSource::builtin, {}}).validation_failure_effect ==
              Effect::not_applied);
int main() {
    ResultPolicy read(
        {EffectKind::local_read, Idempotency::idempotent, RetryPolicy::automatic, true});
    ResultPolicy pure({EffectKind::none, Idempotency::idempotent, RetryPolicy::automatic, false});
    check(read.decide({ResultSource::owner_failure, {}}).effect == Effect::unknown);
    auto missing = irreversible.decide({ResultSource::returned, {}});
    check(missing.code == ResultRuleCode::ok && missing.effect == Effect::unknown &&
          missing.failure_retry == Retry::reconcile_first);
    auto applied = irreversible.decide({ResultSource::returned, Effect::applied});
    check(applied.route == ResultRoute::validate &&
          applied.validation_failure_effect == Effect::applied &&
          applied.failure_retry == Retry::do_not_retry);
    auto rejected = irreversible.decide(
        {ResultSource::owner_failure, Effect::not_started, true, Retry::correct_input});
    check(rejected.route == ResultRoute::rejected &&
          rejected.failure_retry == Retry::correct_input);
    auto failed =
        irreversible.decide({ResultSource::owner_failure, Effect::applied, true, Retry::safe});
    check(failed.route == ResultRoute::failed && failed.failure_retry == Retry::safe);
    check(pure.decide({ResultSource::returned, Effect::applied}).report_effect);
    check(pure.decide({ResultSource::prevalidated_complete, Effect::applied}).report_effect);
    check(!pure.decide({ResultSource::owner_failure, Effect::applied}).report_effect);
    check(pure.decide({ResultSource::returned, {}}).effect == Effect::none);
    check(pure.decide({ResultSource::builtin, Effect::applied}).code ==
          ResultRuleCode::invalid_facts);
    check(pure.decide({ResultSource::prevalidated_complete, {}}).code ==
          ResultRuleCode::invalid_facts);
    check(pure.decide({ResultSource::returned, Effect::none, true}).code ==
          ResultRuleCode::invalid_facts);
    check(pure.decide({ResultSource::returned, static_cast<Effect>(99)}).code ==
          ResultRuleCode::invalid_facts);
    check(pure.decide({static_cast<ResultSource>(99), {}}).code == ResultRuleCode::invalid_facts);
    ResultPolicy bad(
        {EffectKind::local_write, Idempotency::non_idempotent, RetryPolicy::automatic, true});
    check(bad.status() == ResultRuleCode::invalid_policy);
    check(bad.decide({ResultSource::returned, Effect::none}).code ==
          ResultRuleCode::invalid_policy);
    std::size_t policies = 0, plans = 0;
    for (int kind = 0; kind < 6; ++kind)
        for (int idem = 0; idem < 3; ++idem)
            for (int retry = 0; retry < 3; ++retry)
                for (bool required : {false, true}) {
                    ResultPolicy policy({static_cast<EffectKind>(kind),
                                         static_cast<Idempotency>(idem),
                                         static_cast<RetryPolicy>(retry), required});
                    if (policy.status() != ResultRuleCode::ok)
                        continue;
                    ++policies;
                    for (int effect = -1; effect < 5; ++effect) {
                        std::optional<Effect> receipt =
                            effect == -1 ? std::nullopt
                                         : std::optional<Effect>(static_cast<Effect>(effect));
                        auto p = policy.decide({ResultSource::returned, receipt});
                        check(p.code == ResultRuleCode::ok &&
                              p.validation_failure_effect == p.effect);
                        check(p.route == (effect == -1 && kind != 0 && required
                                              ? ResultRoute::missing_receipt
                                              : ResultRoute::validate));
                        if (receipt)
                            check(p.effect == *receipt);
                        ++plans;
                        for (bool requested : {false, true})
                            for (int override_retry = -1; override_retry < 4; ++override_retry) {
                                std::optional<Retry> authored =
                                    override_retry == -1
                                        ? std::nullopt
                                        : std::optional<Retry>(static_cast<Retry>(override_retry));
                                auto f = policy.decide(
                                    {ResultSource::owner_failure, receipt, requested, authored});
                                check(f.code == ResultRuleCode::ok);
                                check((f.route == ResultRoute::rejected) ==
                                      (requested && f.effect == Effect::not_started));
                                if (authored)
                                    check(f.failure_retry == *authored);
                                ++plans;
                            }
                    }
                }
    check(policies == 86 && plans == 5676);
    std::cout << policies << " immutable result policies; " << plans << " typed plans passed\n";
}
