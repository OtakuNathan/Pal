#include "role_semantic_receipt.hpp"
#include "role_semantic_auxiliary.hpp"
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
  namespace aux = pal::native_v1::model::role_semantic_aux;
  using A = aux::Kind;
  using AC = aux::Code;
  aux::Owner count(1, static_cast<unsigned>(A::count), "endpoint", "model", "shape");
  assert(count.finish().code == AC::missing);
  assert(count.observe({A::preflight, true, "", "model", ""}).code == AC::count);
  assert(!count.observe({A::started, true}).received);
  assert(count.observe({A::started, true}).code == AC::duplicate);
  assert(count.observe({A::count, false}).code == AC::count);
  assert(count.observe({A::count, true}).received);
  assert(count.observe({A::count, true}).code == AC::duplicate);
  assert(count.finish().received);
  assert(count.finish().code == AC::missing);
  aux::Owner compact(1, static_cast<unsigned>(A::transaction), "endpoint", "model", "shape");
  assert(compact.observe({A::transaction, true, "other", "model", "shape"}).code == AC::changed_endpoint);
  assert(compact.observe({A::transaction, true, "endpoint", "model", "shape"}).received);
  assert(compact.finish().received);
}
