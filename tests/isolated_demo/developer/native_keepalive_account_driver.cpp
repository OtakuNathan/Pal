#include "keepalive_account.hpp"
#include <cstdlib>
#include <cstdio>

namespace k = pal::native_v1::model::keepalive;
#define REQUIRE(...)                                                                                                                                           \
  do {                                                                                                                                                         \
    if(!(__VA_ARGS__)) {                                                                                                                                       \
      std::fprintf(stderr, "keepalive account check at %d\n", __LINE__);                                                                                       \
      std::abort();                                                                                                                                            \
    }                                                                                                                                                          \
  } while(false)
k::Command command(k::Action action, std::uint64_t id = 0, std::string epoch = "old", double now = 100.) {
  k::Command result{action, id, std::move(epoch), "binding", now, now};
  result.terms = {.05, 1.25, 5., 2., 1800, 16};
  result.usage = {40010, 10, 0, 40000, 5, true, true, true, false, false, 0};
  result.provider = "fixture";
  return result;
}
int main() {
  k::Book book;
  auto capture = book.apply(command(k::Action::capture));
  REQUIRE(capture.accepted && capture.id && capture.budget == 19 && capture.target == 40000);
  auto id = capture.id;
  REQUIRE(book.apply(command(k::Action::begin, id)).accepted);
  REQUIRE(!book.apply(command(k::Action::begin, id)).accepted);
  auto next = book.apply(command(k::Action::capture, 0, "new", 101.));
  REQUIRE(next.accepted && next.id != id);
  REQUIRE(!book.apply(command(k::Action::current, id)).accepted);
  auto settled = command(k::Action::settle, id, "old", 102.);
  settled.accepted = true;
  settled.usage.cached = 40000;
  settled.usage.written = 0;
  auto stale = book.apply(settled);
  REQUIRE(stale.code == k::Code::ok && !stale.accepted && stale.last_cost == 2035 && !stale.in_flight);
  REQUIRE(book.apply(settled).code == k::Code::invalid);
  REQUIRE(book.apply(command(k::Action::snapshot, 0, "", 102.)).id == next.id);
  id = next.id;
  double now = 103.;
  std::uint64_t renewals = 0;
  for(; renewals < 20; ++renewals) {
    auto snap = book.apply(command(k::Action::snapshot, 0, "", now));
    if(snap.decision == k::Decision::compact) break;
    REQUIRE(snap.decision == k::Decision::heartbeat);
    REQUIRE(book.apply(command(k::Action::begin, id, "new", now)).accepted);
    auto settle = command(k::Action::settle, id, "new", now + 1);
    settle.started = now;
    settle.accepted = true;
    settle.usage.cached = 40000;
    settle.usage.written = 0;
    auto renewed = book.apply(std::move(settle));
    REQUIRE(renewed.accepted && renewed.renewals == renewals + 1);
    now += 2;
  }
  REQUIRE(renewals > 0 && renewals < 20);
  REQUIRE(book.apply(command(k::Action::claim, id, "new", now)).accepted);
  REQUIRE(!book.apply(command(k::Action::claim, id, "new", now)).accepted);
  REQUIRE(!book.apply(command(k::Action::consume, id, "wrong", now)).accepted);
  REQUIRE(book.apply(command(k::Action::consume, id, "new", now)).accepted);
  REQUIRE(!book.apply(command(k::Action::consume, id, "new", now)).accepted);
}
