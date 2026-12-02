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
int main() {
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
