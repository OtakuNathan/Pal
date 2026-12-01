#include "history_cut.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "History cut driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::history;
void check(bool v) {
  if(!v) {
    std::cerr << "history cut contract failed\n";
    std::abort();
  }
}
void current(CutAuthority const& a, OwnerStamp const& expected) {
  auto r = a.read();
  check(r.status == Status::ok && r.stamp == expected);
}
int main() {
  OwnerStamp initial{"inc", "cut", 0, 0, 0, 0};
  CutAuthority owner(initial);
  OwnerStamp first{"inc", "first", 0, 2, 1, 0};
  auto change = owner.prepare(Change::promote, initial, first);
  check(change.status == Status::ok);
  current(owner, initial);
  check(owner.prepare(Change::promote, initial, first).status == Status::busy);
  check(owner.publish({change.ticket.value + 1}) == Status::wrong_ticket);
  current(owner, initial);
  check(owner.abort(change.ticket) == Status::ok);
  check(owner.publish(change.ticket) == Status::wrong_ticket);
  current(owner, initial);
  auto next = owner.prepare(Change::promote, initial, first);
  check(next.status == Status::ok && next.ticket != change.ticket);
  check(owner.publish(next.ticket) == Status::ok);
  current(owner, first);
  check(owner.prepare(Change::promote, initial, first).status == Status::stale);
  check(owner.prepare(Change::promote, first, first).status == Status::invalid);
  OwnerStamp installed{"inc", "installed", 1, 0, 2, 1};
  auto install = owner.prepare(Change::install, first, installed);
  check(install.status == Status::ok);
  check(owner.publish(install.ticket) == Status::ok);
  current(owner, installed);
  OwnerStamp reset{"next-inc", "reset", 0, 0, 0, 0};
  auto r = owner.prepare(Change::reset, installed, reset);
  check(r.status == Status::ok && owner.publish(r.ticket) == Status::ok);
  current(owner, reset);
  check(owner.prepare(Change::promote, installed, first).status == Status::stale);
  OwnerStamp restored{"saved", "saved-cut", 3, 1, 42, 8};
  auto restore = owner.prepare(Change::restore, reset, restored);
  check(restore.status == Status::ok && owner.publish(restore.ticket) == Status::ok);
  current(owner, restored);
  // Explicit wrong-thread refusal; no mutable sharing.
  std::thread other([&] {
    check(owner.read().status == Status::wrong_owner);
    check(owner.prepare(Change::restore, restored, initial).status == Status::wrong_owner);
  });
  other.join();
  current(owner, restored);
  auto full = restored;
  full.revision = std::numeric_limits<std::uint64_t>::max();
  CutAuthority exhausted(full);
  auto overflow = full;
  overflow.revision = 0;
  overflow.whole += 1;
  overflow.cut_id = "overflow";
  check(exhausted.prepare(Change::promote, full, overflow).status == Status::invalid);
  CutAuthority invalid({"", "", 0, 0, 0, 0});
  check(invalid.read().status == Status::invalid);
  std::cout << "history cut reservation and CAS passed\n";
}
