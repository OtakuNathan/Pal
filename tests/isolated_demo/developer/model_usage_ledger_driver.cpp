#include "usage_ledger.hpp"
#include "usage_observation.hpp"
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Model usage ledger must compile without exceptions
#endif
using namespace pal::native_v1::model::usage;
int main() {
    Ledger ledger;
    if (ledger.apply(ReadSnapshot{}).code != Code::unavailable)
        return 1;
    if (!ledger.apply(Configure{"fixture", "stamp"}).accepted)
        return 2;
    Identity id{" e ", "model", "provider"};
    Facts facts;
    facts.input = 100;
    facts.cached = 80;
    facts.uncached = 20;
    facts.output = 10;
    facts.reported = true;
    facts.cost = 0.2;
    facts.fields = {"input_tokens", "cached_input_tokens", "cache_write_input_tokens",
                    "output_tokens", "cost"};
    auto accepted = ledger.apply(Attempt{id, "attempt", true, false, facts, 0.});
    if (accepted.code != Code::ok || !accepted.accepted ||
        ledger.apply(Attempt{id, "attempt", true, false, facts, 0.}).accepted)
        return 3;
    if (!ledger.apply(Success{id, facts, 1, true}).accepted ||
        !ledger.apply(FailedRequest{"e"}).accepted)
        return 4;
    if (!ledger.apply(Attempt{id, "keep", true, true, facts, 0.1}).accepted)
        return 5;
    auto result = ledger.apply(ReadSnapshot{});
    if (!result.snapshot || result.snapshot->total.input_tokens != 100 ||
        result.snapshot->total.request_count != 2 ||
        result.snapshot->total.provider_request_count != 1 ||
        result.snapshot->keepalive.input_tokens != 100 ||
        result.snapshot->by_endpoint.size() != 1 ||
        result.snapshot->by_endpoint[0].endpoint_id != "e" ||
        result.snapshot->estimated_keepalive_cost != 0.1 || result.snapshot->known_cost != 0.4)
        return 6;
    if (!ledger.apply(FailedAttempt{id}).accepted)
        return 7;
    result = ledger.apply(ReadSnapshot{});
    if (result.snapshot->total.cost_complete ||
        result.snapshot->total.cost_unknown_attempt_count != 1 ||
        result.snapshot->total.cache_partition_reported ||
        result.snapshot->total.reported_fields.size() != 0)
        return 8;

    Ledger overflow;
    if (!overflow.apply(Configure{"fixture", "stamp"}).accepted)
        return 9;
    Facts large;
    large.input = std::numeric_limits<std::int64_t>::max();
    if (!overflow.apply(Success{id, large, 1, false}).accepted)
        return 10;
    Facts next;
    next.input = 1;
    auto refusal = overflow.apply(Success{{"other", "model", "provider"}, next, 1, false});
    if (refusal.code != Code::overflow)
        return 11;
    auto preserved = overflow.apply(ReadSnapshot{});
    if (preserved.snapshot->by_endpoint.size() != 1 ||
        preserved.snapshot->total.request_count != 1 ||
        preserved.snapshot->total.input_tokens != static_cast<std::uint64_t>(large.input))
        return 12;

    Ledger joined;
    Identity exact{"endpoint", "model", "provider"};
    if (!joined.apply(Configure{"fixture", "stamp"}).accepted)
        return 13;
    if (!joined.apply(Attempt{exact, "first", true, false, facts, 0}).accepted ||
        !joined.apply(Attempt{exact, "second", true, false, facts, 0}).accepted ||
        !joined.apply(Attempt{exact, "failed", false, false, facts, 0}).accepted ||
        !joined.apply(Attempt{exact, "keepalive", true, true, facts, 0}).accepted)
        return 14;
    for (auto invalid :
         {std::vector<std::string>{"missing"}, {"failed"}, {"keepalive"}, {"first", "first"}})
        if (joined.finish_joined("endpoint", "model", facts, invalid.size(), invalid).code !=
            Code::invalid)
            return 15;
    if (joined.finish_joined("endpoint", "another-model", facts, 1, {"first"}).code !=
            Code::invalid ||
        joined.finish_joined("endpoint", "model", facts, 2, {"first"}).code != Code::invalid ||
        joined.apply(ReadSnapshot{}).snapshot->total.successful_request_count != 0)
        return 16;
    auto logical = facts;
    logical.input = 2 * facts.input;
    logical.output = 2 * facts.output;
    if (!joined.finish_joined("endpoint", "model", logical, 2, {"first", "second"}).accepted)
        return 17;
    if (joined.finish_joined("endpoint", "model", facts, 1, {"first"}).code != Code::invalid)
        return 18;
    auto after = joined.apply(ReadSnapshot{}).snapshot;
    if (!after || after->total.successful_request_count != 1 ||
        after->total.provider_response_count != 2 ||
        after->total.latest_provider_response_count != 2 ||
        after->total.latest_input_tokens != 200 || after->total.input_tokens != 300)
        return 19;
    Ledger ordinary;
    if (ordinary.finish_human(exact, facts, true, true).code != Code::unavailable)
        return 20;
    if (!ordinary.apply(Configure{"joined_human_model_submissions", "stamp"}).accepted)
        return 21;
    if (ordinary.finish_human(exact, {}, true, true).code != Code::invalid ||
        ordinary.finish_human(exact, facts, false, true).code != Code::invalid)
        return 22;
    auto observed = ordinary.finish_human(exact, facts, true, true);
    if (!observed.snapshot || observed.snapshot->total.request_count != 1 ||
        observed.snapshot->total.provider_response_count != 1 ||
        observed.snapshot->total.input_tokens != 100)
        return 23;
    observed = ordinary.finish_human(exact, {}, false, false);
    if (!observed.snapshot || observed.snapshot->total.failed_request_count != 1 ||
        observed.snapshot->total.failed_attempt_count != 0)
        return 24;
    observed = ordinary.finish_human(exact, {}, true, false);
    if (!observed.snapshot || observed.snapshot->total.failed_request_count != 2 ||
        observed.snapshot->total.failed_attempt_count != 1 ||
        observed.snapshot->total.request_count != 3 ||
        observed.snapshot->total.provider_response_count != 1 ||
        observed.snapshot->by_endpoint[0].request_count != 3)
        return 25;
    // Reverse two actual ledger snapshots. The consumer must not regress
    // to the older aggregate, and a missing receipt remains sticky.
    Ledger ordered;
    if (!ordered.apply(Configure{"parallel", "stamp"}).accepted)
        return 26;
    auto initial = ordered.apply(ReadSnapshot{});
    auto older = ordered.finish_human(exact, facts, true, true);
    auto newer = ordered.finish_human(exact, facts, true, true);
    if (!initial.snapshot || initial.snapshot->revision != 1 || !older.snapshot ||
        older.snapshot->revision != 2 || !newer.snapshot || newer.snapshot->revision != 3)
        return 27;
    Observation view;
    if (view.accept(std::move(initial)) != Code::ok || view.accept(std::move(newer)) != Code::ok ||
        view.accept(std::move(older)) != Code::ok || !view.view() || view.view()->revision != 3 ||
        view.view()->total.request_count != 2)
        return 28;
    if (view.accept({Code::overflow}) != Code::overflow || view.view() ||
        view.accept(ordered.apply(ReadSnapshot{})) != Code::ok || view.view())
        return 29;
}
