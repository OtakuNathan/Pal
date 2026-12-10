#include "role_semantic_receipt.hpp"
#include <cassert>
#include <thread>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error role semantic receipt owner must compile without exceptions
#endif
int main() {
  namespace r = pal::native_v1::model::role_semantic;
  using K = r::Kind;
  using C = r::Code;
  r::Owner stream(1, "request");
  assert(stream.observe({K::update, true, "", 0}).code == C::sequence);
  assert(stream.observe({K::retry, true, "root", 0, 500, 2}).code == C::ok);
  assert(stream.observe({K::advice, true}).code == C::advice);
  assert(stream.observe({K::retry, true, "other", 1, 500, 2}).code == C::retry_identity);
  assert(stream.observe({K::retry, true, "root-retry-1", 1, 500, 2}).code == C::ok);
  assert(stream.observe({K::accept, true, "wrong"}).code == C::accept);
  assert(stream.observe({K::accept, true, "root-retry-2"}).identity == "root-retry-2");
  assert(stream.observe({K::accept, true, "root-retry-2"}).code == C::accept);
  assert(stream.observe({K::attempt, true, "not-the-first"}).code == C::attempt);
  assert(stream.observe({K::attempt, true, "root-retry-2"}).code == C::ok);
  assert(stream.observe({K::attempt, true, "root-retry-2"}).code == C::attempt);
  assert(stream.observe({K::update, true, "", 1}).code == C::sequence);
  assert(stream.observe({K::update, true, "", 0, 0, 0, false}).code == C::response);
  assert(stream.observe({K::update, true, "", 0}).code == C::ok);
  assert(stream.observe({K::terminal, true, "", 1}).code == C::ok);
  assert(stream.observe({K::update, true, "", 2}).code == C::sequence);
  assert(stream.finish({{"unknown"}}).code == C::terminal_attempts);
  assert(stream.finish({{"root-retry-2"}}).explicit_attempts);
  assert(stream.finish({{}}).code == C::missing_terminal);
  r::Owner advice(1, "request");
  assert(advice.observe({K::advice, true}).code == C::ok);
  assert(!advice.finish({{}}).explicit_attempts);
  r::Owner other(1, "request");
  r::Code outcome = C::ok;
  std::thread caller([&] { outcome = other.observe({K::accept, true, "a"}).code; });
  caller.join();
  assert(outcome == C::wrong_thread);
  assert(other.finish({{}}).code == C::missing_terminal);
}
