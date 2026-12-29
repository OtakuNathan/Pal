#pragma once
#include <lease/lease.hpp>
#include "pal_native/resident.hpp"
#include "pal_native/bind_once.hpp"
#include "pal_native/storage/owner.hpp"
#include "../../src/detail/notification.hpp"
#include "../../src/detail/serial_number.hpp"
#include "../isolated_demo/developer/fixture_worker.hpp"
#if __has_include(<flux_foundry/utility/concurrent_queues.h>)
#include <flux_foundry/utility/concurrent_queues.h>
#else
#include <utility/concurrent_queues.h>
#endif
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

namespace fixture {
namespace n = pal::native_v1;
using Signal = n::detail::Notification;

// The driver and receipt workers can fail checks concurrently. A final ticket
// is taken once all workers have joined.
class Failures {
  n::detail::SerialIssuer numbers_;
  std::uint64_t ticket() const noexcept {
    auto value = numbers_.next();
    if(!value) std::abort();
    return *value;
  }

public:
  void report(std::string message) const {
    std::fputs(message.c_str(), stderr);
    (void)ticket();
  }
  [[nodiscard]] std::uint64_t finish() const noexcept { return ticket() - 1; }
};

// One owner appends, the driver snapshots a published prefix. A reader
// never walks past the first missing notification. Entries are immutable
// until the owner has joined and the corpus releases the fixture.
template <class T> class Journal final {
  struct Entry {
    std::optional<T> value;
    std::unique_ptr<Entry> next;
    Signal ready;
  };
  Entry first_;
  Entry* tail_ = &first_;

public:
  Journal() = default;
  Journal(Journal const&) = delete;
  Journal& operator=(Journal const&) = delete;
  ~Journal() {
    while(first_.next) {
      auto retired = std::exchange(first_.next, nullptr);
      auto next = std::exchange(retired->next, nullptr);
      lease::access::make_rw(first_.next).assign(n::transfer::move(next));
    }
  }
  void append(T value) noexcept {
    auto next = n::storage::try_owner<Entry>();
    if(!next) std::abort();
    auto* here = tail_;
    here->value.emplace(n::transfer::move(value));
    here->next.reset(next.release());
    tail_ = here->next.get();
    here->ready.notify();
  }
  std::vector<T> copy() const {
    std::vector<T> values;
    for(auto* e = &first_; e->ready.sent(); e = e->next.get()) values.push_back(*e->value);
    return values;
  }
  std::size_t size() const {
    std::size_t total = 0;
    for(auto* e = &first_; e->ready.sent(); e = e->next.get()) ++total;
    return total;
  }
};

// Tests read pending() and take() on one driver thread. Only the resident
// produces requests. Overflow is a fixture error, never a synthetic refusal.
template <class T> class Inbox final {
  flux_foundry::spsc_queue<T, 16> wire_;
  std::deque<T> collected_;
  void receive() {
    while(auto item = wire_.try_pop()) collected_.push_back(item.steal());
  }

public:
  void submit(T value) noexcept {
    if(!wire_.try_emplace(n::transfer::move(value))) std::abort();
  }
  std::optional<T> take(std::chrono::milliseconds timeout) {
    auto limit = std::chrono::steady_clock::now() + timeout;
    for(;;) {
      receive();
      if(!collected_.empty()) {
        auto item = std::exchange(collected_.front(), T{});
        collected_.pop_front();
        return item;
      }
      if(std::chrono::steady_clock::now() >= limit) return {};
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
  }
  std::size_t pending() {
    receive();
    return collected_.size();
  }
};

inline std::unique_ptr<n::Resident> start(n::Limits limits, n::ResidentPorts ports) {
  auto value = n::Resident::create(limits, n::transfer::move(ports));
  if(!std::holds_alternative<std::unique_ptr<n::Resident>>(value)) std::abort();
  return std::get<std::unique_ptr<n::Resident>>(n::transfer::move(value));
}
template <class Predicate> bool wait(Predicate predicate, std::chrono::milliseconds timeout) {
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  while(std::chrono::steady_clock::now() < deadline) {
    if(predicate()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return predicate();
}
}
