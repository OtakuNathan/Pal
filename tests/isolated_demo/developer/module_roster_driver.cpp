#include "module_roster.hpp"
#include <cassert>
#include <thread>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Module roster driver requires exception-disabled compilation
#endif

int main() {
  using namespace pal::native_v1::kernel;
  using S = ModuleNameRelation::State;
  using E = ModuleNameRelation::Event;
  assert(module_name_target(S::Vacant, E::Claim) == S::Self);
  assert(!module_name_target(S::Self, E::Claim));
  assert(!module_name_target(S::Other, E::Claim));
  assert(module_name_target(S::Vacant, E::Release) == S::Vacant);
  assert(module_name_target(S::Self, E::Release) == S::Vacant);
  assert(module_name_target(S::Other, E::Release) == S::Other);

  ResidentModuleRoster owner;
  assert(owner.read().rows.empty());
  assert(owner.claim({"", 1}).code == ModuleCode::invalid);
  auto first = owner.claim({"first", 1});
  auto second = owner.claim({"second", 2});
  assert(first.code == ModuleCode::ok && first.ticket && first.payload == 1);
  assert(second.code == ModuleCode::ok && second.ticket > first.ticket);
  assert(owner.claim({"first", 3}).code == ModuleCode::duplicate);
  assert(owner.claim({"third", 2}).code == ModuleCode::invalid);
  assert(owner.release({"first", second.ticket}).ticket == 0);
  assert(owner.lookup("first").ticket == first.ticket);
  assert(owner.release({"first", first.ticket}).payload == 1);
  auto replacement = owner.claim({"first", 4});
  assert(replacement.ticket > second.ticket && replacement.payload == 4);
  assert(owner.release({"first", first.ticket}).ticket == 0);
  auto view = owner.read();
  assert(view.rows.size() == 2 && view.rows.front().id == "second" && view.rows.back().id == "first");
  assert(view.rows.back().ticket == replacement.ticket);
  bool foreign = false;
  std::thread worker([&] { foreign = owner.release({"first", replacement.ticket}).code == ModuleCode::foreign_owner; });
  worker.join();
  assert(foreign && owner.lookup("first").ticket == replacement.ticket);
  assert(owner.release({"second", second.ticket}).payload == 2);
  assert(owner.release({"first", replacement.ticket}).payload == 4);
  assert(owner.release({"first", replacement.ticket}).ticket == 0);
  assert(owner.read().rows.empty());
}
