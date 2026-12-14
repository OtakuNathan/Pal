#include "read_window.hpp"
#include <array>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
using namespace pal::native_v1::execution;
using namespace pal::native_v1::execution::read_window;
#define CHECK(x)                                                                                                                                               \
  do {                                                                                                                                                         \
    if(!(x)) {                                                                                                                                                 \
      std::fprintf(stderr, "read window line %d\n", __LINE__);                                                                                                 \
      std::exit(1);                                                                                                                                            \
    }                                                                                                                                                          \
  } while(false)
int main() {
  constexpr Candidate read{EffectKind::local_read, Isolation::detached};
  std::array<Candidate, 9> batch;
  batch.fill(read);
  CHECK(!Window::plan({}));
  CHECK(Window::plan(batch)->size() == 8);
  for(auto barrier : {Candidate{}, Candidate{EffectKind::local_read}, Candidate{EffectKind::local_write, Isolation::detached},
                      Candidate{EffectKind::external_write, Isolation::detached}, Candidate{EffectKind::control, Isolation::detached}}) {
    batch[3] = barrier;
    CHECK(Window::plan(batch)->size() == 3);
    CHECK(!Window::plan(std::span(batch).subspan(3)));
  }
  batch[3] = read;
  std::array<std::size_t, 8> slots{0, 1, 2, 3, 4, 5, 6, 7};
  do {
    Window w(*Window::plan(batch));
    CHECK(w.receive(8, Outcome::success) == Receipt::invalid);
    for(auto i : slots) {
      CHECK(!w.claim() && !w.settled());
      CHECK(w.receive(i, i == 2 ? Outcome::failed : Outcome::success) == (i == slots.back() ? Receipt::joined : Receipt::stored));
      CHECK(w.receive(i, Outcome::success) == Receipt::invalid);
    }
    for(std::size_t i = 0; i < 8; i++) {
      CHECK(!w.settled() && !w.stop());
      CHECK(w.settle(i, Delivery::committed) == Settlement::invalid);
      auto c = w.claim();
      CHECK(c && c->index == i && c->outcome == (i == 2 ? Outcome::failed : Outcome::success));
      CHECK(!w.claim() && w.settle((i + 1) % 8, Delivery::committed) == Settlement::invalid);
      CHECK(w.settle(i, Delivery::committed) == (i == 2 ? Settlement::failure_committed : Settlement::success_committed));
    }
    CHECK(w.settled() && !w.claim() && !w.discarded());
  } while(std::next_permutation(slots.begin(), slots.end()));
  for(std::size_t stop = 0; stop < 8; stop++) {
    Window w(*Window::plan(batch)), rejected(*Window::plan(batch));
    for(auto i : slots) {
      if(i == stop) CHECK(w.stop() && !w.stop());
      CHECK(!w.discarded());
      CHECK(w.receive(i, Outcome::success) == (i == 7 ? Receipt::discarded : Receipt::stored));
      CHECK(rejected.receive(i, Outcome::success) != (Receipt::invalid));
    }
    CHECK(w.discarded() && !w.settled() && !w.claim());
    for(std::size_t i = 0; i < stop; i++) {
      CHECK(rejected.claim());
      CHECK(rejected.settle(i, Delivery::committed) == Settlement::success_committed);
    }
    CHECK(rejected.claim());
    CHECK(rejected.settle(stop, Delivery::rejected) == Settlement::discarded);
    CHECK(rejected.discarded() && !rejected.settled() && !rejected.claim());
  }
}
