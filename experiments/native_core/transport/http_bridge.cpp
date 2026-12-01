#include "http_bridge.hpp"
#include <uv.h>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace pal::native_v1::http {
namespace {
Failure unavailable(FailureKind kind = FailureKind::unavailable) noexcept { return {kind, SubmissionExtent::not_connected}; }
bool terminal(Observation const& v) noexcept {
  return std::holds_alternative<End>(v) || std::holds_alternative<Cancelled>(v) || std::holds_alternative<Failure>(v);
}
}
struct Bridge::State {
  struct PoolEntry {
    ProxyPolicy proxy;
    std::optional<std::string> ca;
    bool retired = false;
    std::unique_ptr<Pool> native;
  };
  struct Exchange final : Receiver {
    State& state;
    PoolId pool;
    std::optional<Request> request;
    std::optional<RequestId> native;
    std::optional<Observation> result;
    bool waiter = false, borrowed = false, cancel_requested = false, cancel_sent = false, closing = false, settled = false;
    Exchange(State& s, PoolId p, Request r) : state(s), pool(p), request(std::move(r)) {}
    void resume(Observation&& v) noexcept override {
      std::lock_guard lock(state.mutex);
      borrowed = false;
      if(terminal(v)) settled = true;
      if(!cancel_requested || settled) result.emplace(std::move(v));
      state.cv.notify_all();
      state.signal();
    }
  };
  std::mutex mutex;
  std::condition_variable cv;
  uv_loop_t* loop = nullptr;
  uv_async_t wake{};
  std::thread::id owner;
  std::map<std::uint64_t, PoolEntry> pools;
  std::map<std::uint64_t, std::shared_ptr<Exchange>> exchanges;
  const std::size_t max_pools, max_exchanges;
  std::uint64_t next_pool = 1, next_exchange = 1;
  bool ready = false, accepting = false, initialized = false, closing = false;
  State(std::size_t p, std::size_t e) : max_pools(p), max_exchanges(e) {}
  void signal() noexcept {
    if(initialized && !closing) (void)uv_async_send(&wake);
  }
  void settle(Exchange& x, Observation value) noexcept {
    x.request.reset();
    x.settled = true;
    x.result.emplace(std::move(value));
    cv.notify_all();
  }
  void process() noexcept {
    std::lock_guard lock(mutex);
    if(closing) return;
    for(auto& [key, xp] : exchanges) {
      auto& x = *xp;
      if(x.settled) continue;
      auto it = pools.find(x.pool.value);
      if(it == pools.end()) {
        settle(x, unavailable(FailureKind::closed));
        continue;
      }
      auto& p = it->second;
      if(x.request) {
        if(x.cancel_requested) {
          settle(x, Cancelled{});
          continue;
        }
        // Admission is not wire submission. The compatibility
        // caller binds its cancellation capability before first pull.
        if(!x.waiter) continue;
        try {
          if(!p.native) {
            auto initialized = Pool::create(*loop, max_exchanges, p.ca, p.proxy);
            if(!initialized) {
              settle(x, Failure{initialized.status.code == PoolInitCode::invalid_capacity ? FailureKind::invalid_request : FailureKind::unavailable,
                                SubmissionExtent::not_connected, initialized.status.system});
              continue;
            }
            p.native = std::move(initialized.pool);
          }
          auto admission = p.native->submit(std::move(*x.request));
          x.request.reset();
          if(auto* f = std::get_if<Failure>(&admission)) {
            settle(x, *f);
            continue;
          }
          x.native = std::get<RequestId>(admission);
        } catch(...) {
          settle(x, unavailable(FailureKind::internal));
          continue;
        }
      }
      if(!x.native || !p.native) {
        settle(x, unavailable(FailureKind::internal));
        continue;
      }
      if(x.cancel_requested && !x.cancel_sent) {
        x.cancel_sent = true;
        x.result.reset();
        p.native->cancel(*x.native);
      }
      if(!x.borrowed && !x.result && (x.waiter || x.cancel_requested)) {
        auto a = p.native->next(*x.native, ReceiverPin(xp));
        if(a == NextAdmission::queued) x.borrowed = true;
        else settle(x, unavailable(FailureKind::internal));
      }
    }
    for(auto it = pools.begin(); it != pools.end();) {
      auto& p = it->second;
      if(!p.retired) {
        ++it;
        continue;
      }
      bool occupied = false, staged = false;
      for(auto const& [id, x] : exchanges)
        if(x->pool.value == it->first && !x->settled) {
          occupied = true;
          staged = staged || x->request.has_value();
        }
      // Issued compatibility handles may first pull after retirement.
      // Retire the physical pool only once all such requests are sent
      // or cancelled; no new admissions are accepted meanwhile.
      if(p.native && !staged) p.native->retire();
      if(!occupied) it = pools.erase(it);
      else ++it;
    }
  }
};
Bridge::Bridge(std::size_t p, std::size_t e) : state_(std::make_unique<State>(p, e)) {}
Bridge::~Bridge() = default;
bool Bridge::attach(uv_loop_s& loop) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  s.owner = std::this_thread::get_id();
  s.loop = &loop;
  s.ready = true;
  if(!s.max_pools || !s.max_exchanges || uv_async_init(&loop, &s.wake, [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->process(); })) {
    s.cv.notify_all();
    return false;
  }
  s.wake.data = &s;
  s.initialized = s.accepting = true;
  s.cv.notify_all();
  return true;
}
void Bridge::shutdown() noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  s.accepting = false;
  s.closing = true;
  s.ready = true;
  for(auto& [id, p] : s.pools) {
    if(p.native) p.native->shutdown();
  }
  for(auto& [id, x] : s.exchanges)
    if(!x->settled && !x->borrowed) s.settle(*x, Cancelled{});
  s.pools.clear();
  if(s.initialized) {
    uv_close(reinterpret_cast<uv_handle_t*>(&s.wake), nullptr);
    s.initialized = false;
  }
  s.cv.notify_all();
}
bool Bridge::await_ready() noexcept {
  auto& s = *state_;
  std::unique_lock lock(s.mutex);
  return s.cv.wait_for(lock, std::chrono::seconds(3), [&] { return s.ready; }) && s.accepting;
}
std::optional<PoolId> Bridge::open_pool(ProxyPolicy proxy, std::optional<std::string> ca) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  if(!s.accepting || s.pools.size() >= s.max_pools || !s.next_pool) return {};
  try {
    auto id = s.next_pool++;
    s.pools.emplace(id, State::PoolEntry{proxy, std::move(ca), false, nullptr});
    return PoolId{id};
  } catch(...) { return {}; }
}
Admission Bridge::submit(PoolId pool, Request r) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  auto p = s.pools.find(pool.value);
  if(!s.accepting || p == s.pools.end() || p->second.retired) return unavailable(FailureKind::closed);
  if(s.exchanges.size() >= s.max_exchanges || !s.next_exchange) return unavailable();
  try {
    auto id = s.next_exchange++;
    s.exchanges.emplace(id, std::make_shared<State::Exchange>(s, pool, std::move(r)));
    s.signal();
    return RequestId{id};
  } catch(...) { return unavailable(FailureKind::internal); }
}
Observation Bridge::next(RequestId id) noexcept {
  auto& s = *state_;
  std::unique_lock lock(s.mutex);
  auto i = s.exchanges.find(id.value);
  if(i == s.exchanges.end() || s.owner == std::this_thread::get_id() || i->second->waiter) return unavailable(FailureKind::closed);
  auto x = i->second;
  x->waiter = true;
  s.signal();
  s.cv.wait(lock, [&] { return x->result.has_value(); });
  auto result = std::move(*x->result);
  x->result.reset();
  x->waiter = false;
  if(terminal(result)) s.exchanges.erase(id.value);
  s.cv.notify_all();
  s.signal();
  return result;
}
bool Bridge::cancel(RequestId id) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  auto it = s.exchanges.find(id.value);
  if(it == s.exchanges.end()) return false;
  it->second->cancel_requested = true;
  s.signal();
  return true;
}
bool Bridge::close_request(RequestId id) noexcept {
  auto& s = *state_;
  std::unique_lock lock(s.mutex);
  auto it = s.exchanges.find(id.value);
  if(it == s.exchanges.end()) return true;
  if(s.owner == std::this_thread::get_id()) return false;
  auto x = it->second;
  x->cancel_requested = x->closing = true;
  s.signal();
  s.cv.wait(lock, [&] { return x->settled; });
  // A concurrent consumer owns its terminal. Do not remove it while its
  // next call still waits on the shared exchange.
  if(!x->waiter) s.exchanges.erase(id.value);
  s.signal();
  return true;
}
bool Bridge::retire(PoolId id) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  auto it = s.pools.find(id.value);
  if(it == s.pools.end()) return false;
  it->second.retired = true;
  s.signal();
  return true;
}
}
