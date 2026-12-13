#include "review_coordinator.hpp"
#include <cassert>
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native review coordinator requires exception-disabled test
#endif
using namespace pal::native_v1::memory;
namespace c = review_coordinator;
int main() {
    review::Lane lane({"", true, false});
    assert(lane.status().ok());
    unsigned serial = 0, writes = 0, validations = 0, lookups = 0;
    bool verified = false;
    std::string digest;
    auto facet = [&](c::FacetRequest value) -> c::FacetReply {
        assert(value.provider == "memory");
        if (value.kind == c::FacetKind::receipt) {
            ++lookups;
            return writes ? c::FacetReply{c::FacetCode::ok, digest, R"(["local-doc"])"}
                          : c::FacetReply{c::FacetCode::absent};
        }
        if (value.kind == c::FacetKind::validate_source) {
            ++validations;
            assert(value.source.find("source_dependencies") != std::string::npos);
            return {verified ? c::FacetCode::ok : c::FacetCode::refused};
        }
        assert(value.kind == c::FacetKind::commit && verified && writes == 0);
        ++writes;
        auto hashed = c::hash(value.requests);
        assert(hashed && *hashed == digest);
        return {c::FacetCode::ok, {}, R"(["local-doc"])", R"({"status":"ok","results":[]})", "ok"};
    };
    std::string route = R"({"endpoint_id":"human","reply_target":{"chat_id":2,"user_id":"u"}})";
    auto run = [&](c::Command input) {
        input.timestamp = "2026-12-09T00:00:00+00:00";
        input.correlation = "fixture-" + std::to_string(++serial);
        return c::run(lane, std::move(input), facet);
    };
    auto initial = run(
        {c::Kind::stage, "proposal", "memory",
         R"({"source_dependencies":null,"opaque":123456789012345678901234567890})", route,
         R"([{"kind":"fact","title":"Preference","summary":"Use explicit types","source_excerpt":"Explicit types","topics":["code"]}])"});
    assert(c::ok(initial));
    auto state = review_state::decode(initial.domain.state);
    assert(state);
    auto id = state->value.at("batch_id").get<std::string>();
    auto wrong = run({c::Kind::get,
                      id,
                      {},
                      {},
                      R"({"endpoint_id":"human","reply_target":{"chat_id":2,"user_id":"other"}})"});
    assert(wrong.domain.code == review_state::Code::refused && !writes && !lookups);
    auto pending = run({c::Kind::get, "", {}, {}, route});
    assert(c::ok(pending));
    assert(!c::ok(run({c::Kind::commit, id})) && !writes);
    c::Command accept{c::Kind::apply, id, {}, {}, route};
    accept.action = {"1", "accept", "c1", ""};
    auto accepted = run(std::move(accept));
    assert(c::ok(accepted));
    auto accepted_state = review_state::decode(accepted.domain.state);
    assert(accepted_state);
    c::Command submit{c::Kind::apply, id, {}, {}, route};
    submit.action = {std::to_string(accepted_state->revision), "submit", "", ""};
    auto authorized = run(std::move(submit));
    assert(c::ok(authorized));
    auto authorization = review_state::decode(authorized.domain.state);
    assert(authorization);
    digest = authorization->value.at("authorization").get<std::string>();
    assert(!digest.empty());
    auto not_verified = run({c::Kind::commit, id});
    assert(!c::ok(not_verified) && !writes && validations == 1);
    verified = true;
    auto committed = run({c::Kind::commit, id});
    assert(c::ok(committed) && committed.result == "ok" && writes == 1 && validations == 2);
    auto repeated = run({c::Kind::commit, id});
    assert(c::ok(repeated) && repeated.result == "ok" && writes == 1 && validations == 2);
    auto final = review_state::decode(repeated.domain.state);
    assert(final && final->phase == review_state::S::Completed &&
           final->source_json.find("123456789012345678901234567890") != std::string::npos);
    assert(lane.apply(review::Close{}).status.ok());
    std::puts("native review coordinator verified");
}
