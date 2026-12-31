#include "review_coordinator.hpp"
#include <cassert>
#include <cstdio>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native review coordinator requires exception-disabled test
#endif
#include <lease/lease.hpp>
using namespace pal::native_v1::memory;
namespace transfer = pal::native_v1::transfer;
namespace c = review_coordinator;
struct Fixture {
  review::Lane lane{{"", true, false}};
  unsigned serial = 0, writes = 0, validations = 0, lookups = 0;
  bool verified = false;
  std::string digest;
  c::FacetReply facet(c::FacetRequest value) {
    assert(value.provider == "memory");
    if(value.kind == c::FacetKind::receipt) {
      ++lookups;
      return writes ? c::FacetReply{c::FacetCode::ok, digest, R"(["local-doc"])", {}, {}, {}} : c::FacetReply{c::FacetCode::absent, {}, {}, {}, {}, {}};
    }
    if(value.kind == c::FacetKind::validate_source) {
      ++validations;
      assert(value.source.find("source_dependencies") != std::string::npos);
      return {verified ? c::FacetCode::ok : c::FacetCode::refused, {}, {}, {}, {}, {}};
    }
    assert(value.kind == c::FacetKind::commit && verified && writes == 0);
    ++writes;
    auto hashed = c::hash(value.requests);
    assert(hashed && *hashed == digest);
    return {c::FacetCode::ok, {}, R"(["local-doc"])", R"({"status":"ok","results":[]})", "ok", {}};
  }
  std::string route = R"({"endpoint_id":"human","reply_target":{"chat_id":2,"user_id":"u"}})";
  c::Receipt run(c::Command input) {
    input.timestamp.assign("2026-12-09T00:00:00+00:00");
    input.correlation.assign("fixture-" + std::to_string(++serial));
    return c::run(&lane, transfer::move(input), [this](c::FacetRequest request) { return facet(transfer::move(request)); });
  }
  void test() {
    assert(lane.status().ok());
    auto initial = run({c::Kind::stage,
                        "proposal",
                        "memory",
                        R"({"source_dependencies":null,"opaque":123456789012345678901234567890})",
                        route,
                        R"([{"kind":"fact","title":"Preference","summary":"Use explicit types","source_excerpt":"Explicit types","topics":["code"]}])",
                        {},
                        {}});
    assert(initial.ok());
    auto state = review_state::decode(initial.domain.state);
    assert(state);
    auto id = state->value.at("batch_id").get<std::string>();
    auto wrong = run({c::Kind::get, id, {}, {}, R"({"endpoint_id":"human","reply_target":{"chat_id":2,"user_id":"other"}})", {}, {}, {}});
    assert(wrong.domain.code == review_state::Code::refused && !writes && !lookups);
    auto pending = run({c::Kind::get, "", {}, {}, route, {}, {}, {}});
    assert(pending.ok());
    assert(!run({c::Kind::commit, id, {}, {}, {}, {}, {}, {}}).ok() && !writes);
    c::Command accept{c::Kind::apply, id, {}, {}, route, {}, {}, {}};
    lease::access::make_rw(accept.action).assign(review_state::Action{"1", "accept", "c1", ""});
    auto accepted = run(transfer::move(accept));
    assert(accepted.ok());
    auto accepted_state = review_state::decode(accepted.domain.state);
    assert(accepted_state);
    c::Command submit{c::Kind::apply, id, {}, {}, route, {}, {}, {}};
    lease::access::make_rw(submit.action).assign(review_state::Action{std::to_string(accepted_state->revision), "submit", "", ""});
    auto authorized = run(transfer::move(submit));
    assert(authorized.ok());
    auto authorization = review_state::decode(authorized.domain.state);
    assert(authorization);
    digest.assign(authorization->value.at("authorization").get<std::string>());
    assert(!digest.empty());
    auto not_verified = run({c::Kind::commit, id, {}, {}, {}, {}, {}, {}});
    assert(!not_verified.ok() && !writes && validations == 1);
    verified = true;
    auto committed = run({c::Kind::commit, id, {}, {}, {}, {}, {}, {}});
    assert(committed.ok() && committed.result == "ok" && writes == 1 && validations == 2);
    auto repeated = run({c::Kind::commit, id, {}, {}, {}, {}, {}, {}});
    assert(repeated.ok() && repeated.result == "ok" && writes == 1 && validations == 2);
    auto final = review_state::decode(repeated.domain.state);
    assert(final && final->phase == review_state::S::Completed && final->source_json.find("123456789012345678901234567890") != std::string::npos);
    assert(lane.apply(review::Close{}).status.ok());
    std::puts("native review coordinator verified");
  }
};
int main() {
  Fixture fixture;
  fixture.test();
}
