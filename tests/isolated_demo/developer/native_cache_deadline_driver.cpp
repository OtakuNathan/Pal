#include "cache_deadline.hpp"
#include "paid_cache_deadline.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Cache deadline policy must compile without exceptions
#endif
namespace r = pal::native_v1::model::reminder;
namespace c = pal::native_v1::model::cache_configuration;
namespace k = pal::native_v1::model::keepalive;
#define REQUIRE(expr)                                                                              \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "failed: %s\n", #expr);                                           \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
static r::Receipt observation(double remaining, std::uint64_t tokens, bool eligible = true,
                              bool present = true) {
    r::Receipt answer;
    answer.present = present;
    answer.eligible = eligible;
    answer.basis = {"scope",    "binding", "epoch", "endpoint", "model",
                    "provider", "source",  1800,    0,          0.};
    answer.context_tokens = tokens;
    answer.remaining = remaining;
    return answer;
}
static r::DeadlinePlan ready(c::View settings, r::Receipt observed, double sampled_at, double now) {
    auto value = r::plan_deadline(std::move(settings), std::move(observed), 1, sampled_at, now);
    REQUIRE(std::holds_alternative<r::DeadlinePlan>(value));
    return std::get<r::DeadlinePlan>(std::move(value));
}
int main(int argc, char** argv) {
    if (argc == 13 && std::strcmp(argv[1], "--paid") == 0) {
        c::View settings{c::Mode::keep_alive, std::strcmp(argv[2], "true") == 0, argv[3], argv[4]};
        auto estimated =
            observation(std::strtod(argv[5], nullptr), std::strtoull(argv[6], nullptr, 10));
        estimated.basis.scope = "pal:resident";
        auto base = r::plan_deadline(settings, std::move(estimated), 1, 0., 0.);
        auto* plan = std::get_if<r::DeadlinePlan>(&base);
        if (!plan) {
            std::puts("refused");
            return 0;
        }
        k::DeadlineKey key{plan->key, 1, 2, "turn-1"};
        if (std::strcmp(argv[11], "true") != 0)
            key.anchor.epoch = "other";
        k::Receipt account;
        account.accepted = std::strcmp(argv[12], "true") == 0;
        account.id = 1;
        account.terms.ttl = std::strtoull(argv[7], nullptr, 10);
        account.expires = std::strtod(argv[8], nullptr);
        account.target = std::strtoull(argv[9], nullptr, 10);
        account.decision = std::strcmp(argv[10], "keepalive") == 0 ? k::Decision::heartbeat
                           : std::strcmp(argv[10], "compact") == 0 ? k::Decision::compact
                                                                   : k::Decision::stop;
        account.renewals = account.decision == k::Decision::compact ? 1 : 0;
        auto value = k::plan_deadline(std::move(settings), std::move(*plan), std::move(key),
                                      std::move(account), 0.);
        if (auto* scheduled = std::get_if<k::DeadlinePlan>(&value))
            std::printf("%.17g %.17g\n", scheduled->notice_at, scheduled->expires_at);
        else
            std::puts("refused");
        return 0;
    }
    if (argc == 8) {
        c::View settings{c::Mode::reminder, std::strcmp(argv[1], "true") == 0, argv[2], argv[3]};
        auto observed =
            observation(std::strtod(argv[4], nullptr), std::strtoull(argv[5], nullptr, 10),
                        std::strcmp(argv[6], "true") == 0, std::strcmp(argv[7], "true") == 0);
        auto value = r::plan_deadline(std::move(settings), std::move(observed), 1, 0., 0.);
        if (auto* scheduled = std::get_if<r::DeadlinePlan>(&value))
            std::printf("%.17g %.17g\n", scheduled->notice_at, scheduled->expires_at);
        else
            std::puts("refused");
        return 0;
    }
    REQUIRE(argc == 1);
    c::View settings{c::Mode::reminder, true, "30", "1024"};
    auto observed = observation(120., 1024);
    auto first = ready(settings, observed, 100., 101.);
    REQUIRE(first.notice_at == 190. && first.expires_at == 220.);
    // Delayed join cannot start another full TTL.
    auto delayed = ready(settings, observed, 100., 200.);
    REQUIRE(delayed.notice_at == 200. && delayed.expires_at == first.expires_at);
    REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(settings, observed, 1, 100., 220.)) ==
            r::DeadlineRefusal::expired);
    REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(settings, observed, 1, 100., 99.)) ==
            r::DeadlineRefusal::invalid);
    auto invalid = observed;
    invalid.remaining = std::numeric_limits<double>::infinity();
    REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(settings, invalid, 1, 100., 101.)) ==
            r::DeadlineRefusal::invalid);
    invalid = observed;
    invalid.remaining = 1900.;
    REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(settings, invalid, 1, 100., 101.)) ==
            r::DeadlineRefusal::invalid);
    auto huge = settings;
    huge.lead_seconds = "999999999999999999999999999999999999999999";
    auto immediate = ready(huge, observed, 100., 101.);
    REQUIRE(immediate.notice_at == 101. && immediate.expires_at == 220.);
    huge.min_prefix_tokens = huge.lead_seconds;
    REQUIRE(std::get<r::DeadlineRefusal>(r::plan_deadline(huge, observed, 1, 100., 101.)) ==
            r::DeadlineRefusal::insufficient_context);
    auto fresh = observation(25., 1024);
    REQUIRE(r::current_deadline(first, settings, fresh, 1, 195., 195.));
    REQUIRE(r::current_deadline(first, settings, observation(0.5, 1024), 1, 219.5, 219.5));
    REQUIRE(!r::current_deadline(first, settings, fresh, 1, 189., 189.));
    REQUIRE(!r::current_deadline(first, settings, fresh, 1, 220., 220.));
    REQUIRE(!r::current_deadline(first, settings, fresh, 2, 195., 195.));
    fresh.basis.epoch = "replacement";
    REQUIRE(!r::current_deadline(first, settings, fresh, 1, 195., 195.));
    fresh.basis.epoch = "epoch";
    fresh.basis.binding = "reconfigured";
    REQUIRE(!r::current_deadline(first, settings, fresh, 1, 195., 195.));
    fresh.basis.binding = "binding";
    settings.mode = c::Mode::keep_alive;
    REQUIRE(!r::current_deadline(first, settings, fresh, 1, 195., 195.));
    REQUIRE(ready(settings, fresh, 195., 195.).mode == c::Mode::keep_alive);
    auto paid_estimate = observation(120., 100000);
    paid_estimate.basis.scope = "pal:resident";
    auto base = ready(settings, paid_estimate, 100., 101.);
    k::DeadlineKey key{base.key, 7, 8, "turn"};
    k::Receipt account;
    account.accepted = true;
    account.id = 7;
    account.terms.ttl = 77;
    account.expires = 160.;
    account.target = 49000;
    account.decision = k::Decision::heartbeat;
    auto paid = std::get<k::DeadlinePlan>(k::plan_deadline(settings, base, key, account, 101.));
    REQUIRE(paid.notice_at == 145. && paid.expires_at == 160. && paid.key == key);
    auto delayed_paid =
        std::get<k::DeadlinePlan>(k::plan_deadline(settings, base, key, account, 151.));
    REQUIRE(delayed_paid.notice_at == 151. && delayed_paid.expires_at == paid.expires_at);
    account.in_flight = true;
    REQUIRE(std::get<k::DeadlineRefusal>(k::plan_deadline(settings, base, key, account, 151.)) ==
            k::DeadlineRefusal::no_action);
    account.in_flight = false;
    account.decision = k::Decision::compact;
    REQUIRE(std::get<k::DeadlineRefusal>(k::plan_deadline(settings, base, key, account, 151.)) ==
            k::DeadlineRefusal::invalid);
    account.renewals = 1;
    REQUIRE(
        std::get<k::DeadlinePlan>(k::plan_deadline(settings, base, key, account, 151.)).action ==
        k::Decision::compact);
    REQUIRE(std::get<k::DeadlineRefusal>(k::plan_deadline(settings, base, key, account, 160.)) ==
            k::DeadlineRefusal::expired);
    key.carrier = 0;
    REQUIRE(std::get<k::DeadlineRefusal>(k::plan_deadline(settings, base, key, account, 151.)) ==
            k::DeadlineRefusal::stale);
    key.carrier = 8;
    account.terms.ttl = 4;
    account.expires = 154.;
    REQUIRE(std::get<k::DeadlineRefusal>(k::plan_deadline(settings, base, key, account, 151.)) ==
            k::DeadlineRefusal::no_action);
}
