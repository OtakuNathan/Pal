#include "file_retained_slots.hpp"
#include <cstdio>
#include <cstdlib>
#include <thread>
namespace execution = pal::native_v1::execution::file_execution;
#define CHECK(x)                                                                                                                                               \
  do {                                                                                                                                                         \
    if(!(x)) {                                                                                                                                                 \
      std::fprintf(stderr, "retained file results %d: %s\n", __LINE__, #x);                                                                                    \
      std::abort();                                                                                                                                            \
    }                                                                                                                                                          \
  } while(false)
using Value = std::unique_ptr<unsigned>;
using Slots = execution::RetainedSlots<Value, Value, 2>;
int main() {
  Slots slots;
  auto first = slots.reserve(), second = slots.reserve();
  CHECK(first && second && !slots.reserve());
  CHECK(slots.publish(*first, std::make_unique<unsigned>(17)));
  auto value = slots.take(*first);
  CHECK(value && **value == 17);
  // Taking a result keeps its credit until the actual metadata ACK and join.
  CHECK(!slots.reserve());
  CHECK(slots.send(*first, std::make_unique<unsigned>(19)));
  auto input = slots.input(*first);
  CHECK(input && **input == 19);
  CHECK(slots.publish(*first, std::make_unique<unsigned>(23), true));
  auto ack = slots.take(*first);
  CHECK(ack && **ack == 23 && slots.release(*first));
  auto reused = slots.reserve();
  CHECK(reused && reused->slot == first->slot && reused->incarnation != first->incarnation);
  CHECK(!slots.take(*first) && !slots.send(*first, {}) && !slots.publish(*first, {}) && !slots.release(*first));
  CHECK(slots.refuse(*reused) && slots.refuse(*second));
  auto withdrawn = slots.reserve();
  CHECK(withdrawn && slots.publish(*withdrawn, std::make_unique<unsigned>(29)));
  CHECK(slots.take(*withdrawn));
  CHECK(slots.withdraw(*withdrawn));
  CHECK(!slots.send(*withdrawn, std::make_unique<unsigned>(31)));
  CHECK(slots.outstanding() == 1 && slots.discard(*withdrawn));
  CHECK(slots.outstanding() == 0);
  // A producer and a consumer exchange owning payloads through real shared
  // Lease loans. Fixed loop bounds make missing ACKs and stale generation
  // reuse fail independently of the topology's structural TLC check.
  execution::RetainedSlots<Value, Value, 1> concurrent;
  constexpr unsigned count = 2000;
  std::thread consumer([&] {
    for(unsigned i = 1; i <= count; ++i) {
      execution::Ticket ticket{0, i};
      std::optional<Value> result;
      while(!(result = concurrent.take(ticket))) std::this_thread::yield();
      CHECK(**result == i);
      CHECK(concurrent.send(ticket, std::make_unique<unsigned>(i + count)));
      while(!(result = concurrent.take(ticket))) std::this_thread::yield();
      CHECK(**result == i + 2 * count);
      CHECK(concurrent.release(ticket));
    }
  });
  for(unsigned i = 1; i <= count; ++i) {
    std::optional<execution::Ticket> ticket;
    while(!(ticket = concurrent.reserve())) std::this_thread::yield();
    CHECK(concurrent.publish(*ticket, std::make_unique<unsigned>(i)));
    std::optional<Value> reply;
    while(!(reply = concurrent.input(*ticket))) std::this_thread::yield();
    CHECK(**reply == i + count);
    CHECK(concurrent.publish(*ticket, std::make_unique<unsigned>(i + 2 * count), true));
  }
  consumer.join();
  CHECK(concurrent.outstanding() == 0);
  std::puts("retained file results: bounded credits, stamped ownership, real ACK and concurrent payloads passed");
}
