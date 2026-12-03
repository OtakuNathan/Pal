#include "stagnation.hpp"
#include <random>
#include <set>
#include <cstdlib>
#include <source_location>
#include <cstdio>
#include <algorithm>
using namespace pal::native_v1::turn_guard;
void check(bool valid, std::source_location source = std::source_location::current()) {
  if(!valid) {
    std::fprintf(stderr, "turn guard check failed at %u\n", source.line());
    std::abort();
  }
}
Verdict reference(std::vector<Stamp> const& history, Policy policy) {
  Verdict v;
  v.last_repeated = history.size() >= 2 && history[history.size() - 1] == history[history.size() - 2];
  auto build = [&](Kind kind, std::size_t n) {
    v.kind = kind;
    for(auto p = history.end() - n; p != history.end(); ++p) v.matched.push_back(p->signature);
    return v;
  };
  if(history.size() >= policy.repeat && std::all_of(history.end() - policy.repeat, history.end(), [&](auto const& s) { return s == history.back(); }))
    return build(Kind::repeat, policy.repeat);
  if(history.size() >= policy.oscillation) {
    const auto start = history.end() - policy.oscillation;
    std::set<std::string> signatures, fingerprints;
    for(auto it = start; it != history.end(); ++it) {
      signatures.insert(it->signature);
      fingerprints.insert(it->fingerprint);
    }
    if(signatures.size() == 2 && start[0].signature == start[2].signature && start[1].signature == start[3].signature && fingerprints.size() <= 2)
      return build(Kind::oscillation, policy.oscillation);
  }
  return v;
}
void authored_contract() {
  const std::string signature = "ff07e64e1c7bae74033006e8c9f15a74921957cbbcc79145ff8fb7d23bb024c9";
  const std::string fingerprint = "35268acb405d625b131a7ec51cde2383b38813617c1294ef635a5afc37d8348c";
  std::string text("输出😀\n\t\0\x7f", sizeof("输出😀\n\t\0\x7f") - 1);
  text.append("\xed\xa0\x80"); // Python's lone high surrogate via surrogatepass
  AuthoredObservation input{"t",
                            "探测\"\\",
                            "prov",
                            {R"json({"a":-0.0,"z":[true,null,1208925819614629174706176]})json"},
                            ResultFields{false, {R"json({"x":["a",1e-07],"\u96ea":"\u503c"})json"}, text}};
  Guard guard({2, 4});
  auto first = guard.observe_authored(input);
  check(first.code == DigestCode::ok && !first.verdict.last_repeated);
  auto second = guard.observe({"t", {{signature, fingerprint}}});
  check(second.kind == Kind::repeat && second.last_repeated && second.matched == std::vector<std::string>{signature, signature});
  // A malformed input cannot consume a window slot. The reusable EVP context
  // must be ready for the next valid observation even after partial input.
  auto malformed = input;
  malformed.args.bytes = "";
  check(guard.observe_authored(malformed).code == DigestCode::invalid_canonical);
  malformed = input;
  std::get<ResultFields>(malformed.result).text = "\xc0\x80";
  check(guard.observe_authored(malformed).code == DigestCode::invalid_text);
  malformed = input;
  std::get<ResultFields>(malformed.result).structured.bytes = "\n";
  check(guard.observe_authored(malformed).code == DigestCode::invalid_canonical);
  auto third = guard.observe_authored(input);
  check(third.code == DigestCode::ok && third.verdict.kind == Kind::repeat && third.verdict.last_repeated);
  guard.clear("t");
  // Long direct spans and boundary flushes must preserve the exact digest.
  std::string body;
  body.reserve(26000);
  for(unsigned i = 0; i < 1000; ++i) body += "abcdefghijklmnopqrstuvwxyz";
  input.result = ResultFields{false, {"null"}, std::move(body)};
  check(guard.observe_authored(input).code == DigestCode::ok);
  auto long_result = guard.observe({"t", {{signature, "8eb3a7baa0e5f2baacca90ba0e8e1a89ef1533c9aef1cb28ec07c2c10da6479e"}}});
  check(long_result.kind == Kind::repeat && long_result.last_repeated);
  guard.clear("t");
  input.result = CanonicalJson{R"json(["extension",{"x":1}])json"};
  check(guard.observe_authored(input).code == DigestCode::ok);
  auto extension = guard.observe({"t", {{signature, "45fc7b2f05712864bb7c1bc4056b47e2eed3e17cfa07c69b973fb7146ca0eb65"}}});
  check(extension.kind == Kind::repeat && extension.last_repeated);
}
int main() {
  authored_contract();
  std::mt19937 random(42);
  for(std::size_t repeat = 1; repeat <= 6; ++repeat)
    for(std::size_t oscillation = 4; oscillation <= 8; ++oscillation) {
      Policy policy{repeat, oscillation};
      Guard native(policy);
      std::unordered_map<std::string, std::vector<Stamp>> records;
      for(int n = 0; n < 3000; ++n) {
        auto turn = std::to_string(random() % 5);
        if(random() % 40 == 0) {
          native.clear(turn);
          records.erase(turn);
          continue;
        }
        std::vector<Stamp> batch;
        unsigned count = random() % 7;
        for(unsigned i = 0; i < count; ++i) batch.push_back({std::to_string(random() % 3), std::to_string(random() % 3)});
        auto& h = records[turn];
        h.insert(h.end(), batch.begin(), batch.end());
        Verdict expected = batch.empty() ? Verdict{Kind::ok, h.size() >= 2 && h[h.size() - 1] == h[h.size() - 2], {}} : reference(h, policy);
        auto actual = native.observe({turn, std::move(batch)});
        check(actual.kind == expected.kind && actual.last_repeated == expected.last_repeated && actual.matched == expected.matched);
      }
    }
}
