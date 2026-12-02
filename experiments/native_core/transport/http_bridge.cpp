#if defined(PAL_NATIVE_REQUIRE_HTTP_NOEXCEPT) && defined(__cpp_exceptions)
#error "HTTP bridge must compile with exceptions disabled"
#endif
#include "http_bridge.hpp"
#define SM_DEF "http_bridge_exchange.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "http_bridge_pull.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "http_bridge_cancel.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "http_bridge_pool.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "transport_bridge_phase.inc"
#include "jacquard/machine.hpp"
#include "bridge_machine.hpp"
#include <uv.h>
#include <condition_variable>
#include <map>
#include <mutex>
#include <new>
#include <thread>

namespace pal::native_v1::http {
namespace {
Failure unavailable(FailureKind kind = FailureKind::unavailable) noexcept { return {kind, SubmissionExtent::not_connected}; }
bool terminal(Observation const& v) noexcept {
  return std::holds_alternative<End>(v) || std::holds_alternative<Cancelled>(v) || std::holds_alternative<Failure>(v);
}
using transport_detail::BridgeMachine;
struct ExchangePhase final : BridgeMachine<ExchangePhase, jacquard::HttpBridgeExchange> {};
struct PullPhase final : BridgeMachine<PullPhase, jacquard::HttpBridgePull> {};
struct CancelPhase final : BridgeMachine<CancelPhase, jacquard::HttpBridgeCancel> {};
struct PoolPhase final : BridgeMachine<PoolPhase, jacquard::HttpBridgePool> {};
struct BridgePhase final : BridgeMachine<BridgePhase, jacquard::TransportBridgePhase> {};
static_assert(ExchangePhase::validate_rulebook() && PullPhase::validate_rulebook() && CancelPhase::validate_rulebook() && PoolPhase::validate_rulebook() &&
              BridgePhase::validate_rulebook());
}
struct Bridge::State {
  using Phase = BridgePhase::State;
  using Event = BridgePhase::Event;
  using ExchangeState = ExchangePhase::State;
  using ExchangeEvent = ExchangePhase::Event;
  using Pull = PullPhase::State;
  using PullEvent = PullPhase::Event;
  using Cancel = CancelPhase::State;
  using CancelEvent = CancelPhase::Event;
  struct PoolEntry {
    ProxyPolicy proxy;
    std::optional<std::string> ca;
    PoolPhase phase;
    std::unique_ptr<Pool> native;
    bool retired() const noexcept { return phase.state() == PoolPhase::State::Retired; }
  };
  struct Exchange final : Receiver {
    // Registry, caller and lower continuation have independent lifetime pins.
    // Every mutable access is under the bridge mutex, not a cross-thread Lease.
    // The wake anchor/caller owns the bridge; the continuation never cycles it.
    std::weak_ptr<State> owner;
    PoolId pool;
    ExchangePhase lifecycle;
    PullPhase pull;
    CancelPhase cancellation;
    std::optional<Request> request;
    std::optional<RequestId> native;
    std::optional<Observation> result;
    Exchange(std::weak_ptr<State> s, PoolId p, Request r) : owner(std::move(s)), pool(p), request(std::move(r)) {}
    bool settled() const noexcept { return lifecycle.state() == ExchangeState::Settled; }
    bool staged() const noexcept { return lifecycle.state() == ExchangeState::Staged; }
    bool waiter() const noexcept { return pull.state() == Pull::Waiting || pull.state() == Pull::Pulling || pull.state() == Pull::Ready; }
    bool borrowed() const noexcept { return pull.state() == Pull::Pulling || pull.state() == Pull::Draining; }
    void request_cancel() noexcept {
      cancellation.advance<CancelEvent::Request>();
      if(!settled() && result) {
        if(terminal(*result)) std::terminate();
        result.reset();
        pull.advance<PullEvent::Discard>();
      }
    }
    void publish(Observation value) noexcept {
      if(settled() || result) std::terminate();
      if(terminal(value)) {
        request.reset();
        native.reset();
        lifecycle.advance<ExchangeEvent::Settle>();
      }
      result.emplace(std::move(value));
      pull.advance<PullEvent::Publish>();
    }
    void resume(Observation&& v) noexcept override {
      auto bridge = owner.lock();
      if(!bridge) return; // no remaining registry/caller owner
      std::lock_guard lock(bridge->mutex);
      if(!borrowed() || lifecycle.state() != ExchangeState::Active || result) std::terminate();
      if(cancellation.state() != Cancel::None && !terminal(v)) pull.advance<PullEvent::Suppress>();
      else publish(std::move(v));
      bridge->cv.notify_all();
      bridge->signal();
    }
  };
  std::mutex mutex;
  std::condition_variable cv;
  uv_loop_t* loop = nullptr; // libuv ABI, only valid through wake close join
  uv_async_t wake{};
  std::thread::id owner;
  std::map<std::uint64_t, PoolEntry> pools;
  std::map<std::uint64_t, std::shared_ptr<Exchange>> exchanges;
  const std::size_t max_pools, max_exchanges;
  std::uint64_t next_pool = 1, next_exchange = 1;
  BridgePhase phase;
  std::shared_ptr<State> wake_anchor;
  State(std::size_t p, std::size_t e) : max_pools(p), max_exchanges(e) {}
  ~State() {
    if(phase.state() != Phase::Fresh && phase.state() != Phase::Joined) std::terminate();
  }
  void signal() noexcept {
    if(phase.state() == Phase::Open && uv_async_send(&wake)) std::terminate();
  }
  void settle(Exchange& x, Observation value) noexcept {
    if(!terminal(value) || x.borrowed()) std::terminate();
    x.publish(std::move(value));
    cv.notify_all();
  }
  void process() noexcept {
    std::lock_guard lock(mutex);
    if(phase.state() != Phase::Open) return;
    for(auto& [key, xp] : exchanges) {
      auto& x = *xp;
      if(x.settled()) continue;
      auto it = pools.find(x.pool.value);
      if(it == pools.end()) std::terminate(); // occupied generations cannot be removed
      auto& p = it->second;
      if(x.staged()) {
        if(!x.request || x.native) std::terminate();
        if(x.cancellation.state() != Cancel::None) {
          settle(x, Cancelled{});
          continue;
        }
        // Admission is not wire submission. The compatibility caller
        // binds its cancellation capability before the first pull.
        if(!x.waiter()) continue;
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
        x.lifecycle.advance<ExchangeEvent::Submit>();
      }
      if(!x.native || !p.native) std::terminate();
      if(x.cancellation.state() == Cancel::Requested) {
        if(!p.native->cancel(*x.native)) {
          // The lower identity is absent; no receiver may still own it.
          // Preserve unknown submission extent for an already active exchange.
          if(x.borrowed()) std::terminate();
          settle(x, Failure{FailureKind::internal, SubmissionExtent::unknown});
          continue;
        }
        x.cancellation.advance<CancelEvent::Send>();
      }
      if(!x.borrowed() && !x.result && (x.waiter() || x.cancellation.state() != Cancel::None)) {
        auto a = p.native->next(*x.native, ReceiverPin(xp));
        if(a == NextAdmission::queued) x.pull.advance<PullEvent::Borrow>();
        else if(a == NextAdmission::unknown) settle(x, Failure{FailureKind::internal, SubmissionExtent::unknown});
        else std::terminate(); // physical owner and credit are exclusive here
      }
    }
    for(auto it = pools.begin(); it != pools.end();) {
      auto& p = it->second;
      if(!p.retired()) {
        ++it;
        continue;
      }
      bool occupied = false, staged = false;
      for(auto const& [id, x] : exchanges)
        if(x->pool.value == it->first && !x->settled()) {
          occupied = true;
          staged = staged || x->staged();
        }
      // Issued compatibility handles may first pull after retirement.
      // Retire the physical pool only after every staged request is sent
      // or cancelled; no new admissions are accepted meanwhile.
      if(p.native && !staged) p.native->retire();
      if(!occupied) it = pools.erase(it);
      else ++it;
    }
  }
  static void wake_closed(uv_handle_t* h) noexcept {
    auto& s = *static_cast<State*>(h->data);
    std::shared_ptr<State> keep;
    {
      std::lock_guard lock(s.mutex);
      s.phase.advance<Event::Closed>();
      s.loop = nullptr;
      keep = std::move(s.wake_anchor);
      s.cv.notify_all();
    }
  }
};
Bridge::Bridge(std::size_t p, std::size_t e) : state_(std::make_shared<State>(p, e)) {}
Bridge::~Bridge() {
  std::lock_guard lock(state_->mutex);
  if(state_->phase.state() == State::Phase::Open) std::terminate();
}
bool Bridge::attach(uv_loop_s& loop) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  if(s.phase.state() != State::Phase::Fresh) return false;
  s.owner = std::this_thread::get_id();
  s.loop = &loop;
  if(!s.max_pools || !s.max_exchanges || uv_async_init(&loop, &s.wake, [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->process(); })) {
    s.phase.advance<State::Event::Refuse>();
    s.loop = nullptr;
    s.cv.notify_all();
    return false;
  }
  s.wake.data = &s;
  s.wake_anchor = state_;
  s.phase.advance<State::Event::Attach>();
  s.cv.notify_all();
  return true;
}
void Bridge::shutdown() noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  auto previous = s.phase.state();
  if(previous == State::Phase::Closing || previous == State::Phase::Joined) return;
  s.phase.advance<State::Event::Stop>();
  for(auto& [id, x] : s.exchanges)
    if(!x->settled()) x->request_cancel();
  for(auto& [id, p] : s.pools)
    if(p.native) p.native->shutdown();
  // Lower shutdown joins every borrowed receipt on its own FF/libuv lane.
  // For an unborrowed exchange no caller/continuation can own a lower result.
  for(auto& [id, x] : s.exchanges)
    if(!x->settled() && !x->borrowed()) s.settle(*x, Cancelled{});
  s.pools.clear();
  if(previous == State::Phase::Open) uv_close(reinterpret_cast<uv_handle_t*>(&s.wake), State::wake_closed);
  s.cv.notify_all();
}
bool Bridge::await_ready() noexcept {
  auto owner = state_;
  auto& s = *owner;
  std::unique_lock lock(s.mutex);
  return s.cv.wait_for(lock, std::chrono::seconds(3), [&] { return s.phase.state() != State::Phase::Fresh; }) && s.phase.state() == State::Phase::Open;
}
std::optional<PoolId> Bridge::open_pool(ProxyPolicy proxy, std::optional<std::string> ca) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  if(s.phase.state() != State::Phase::Open || s.pools.size() >= s.max_pools || !s.next_pool) return {};
  auto id = s.next_pool;
  if(!s.pools.emplace(id, State::PoolEntry{proxy, std::move(ca), {}, nullptr}).second) return {};
  ++s.next_pool;
  return PoolId{id};
}
Admission Bridge::submit(PoolId pool, Request r) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  auto p = s.pools.find(pool.value);
  if(s.phase.state() != State::Phase::Open || p == s.pools.end() || p->second.retired()) return unavailable(FailureKind::closed);
  if(s.exchanges.size() >= s.max_exchanges || !s.next_exchange) return unavailable();
  auto exchange = std::shared_ptr<State::Exchange>(new(std::nothrow) State::Exchange(state_, pool, std::move(r)));
  if(!exchange) return unavailable(FailureKind::internal);
  auto id = s.next_exchange;
  if(!s.exchanges.emplace(id, std::move(exchange)).second) return unavailable(FailureKind::internal);
  ++s.next_exchange;
  s.signal();
  return RequestId{id};
}
Observation Bridge::next(RequestId id) noexcept {
  auto owner = state_;
  auto& s = *owner;
  std::unique_lock lock(s.mutex);
  auto i = s.exchanges.find(id.value);
  if(i == s.exchanges.end() || i->second->waiter()) return unavailable(FailureKind::closed);
  auto x = i->second;
  // A closed wake's thread ID can be recycled later. Only refuse a
  // synchronous owner-loop request that could wait on its own receipt.
  if(s.owner == std::this_thread::get_id() && (s.phase.state() != State::Phase::Joined || !x->result)) return unavailable(FailureKind::closed);
  x->pull.advance<State::PullEvent::Wait>();
  s.signal();
  s.cv.wait(lock, [&] { return x->pull.state() == State::Pull::Ready; });
  if(!x->result) std::terminate();
  auto result = std::move(*x->result);
  x->result.reset();
  x->pull.advance<State::PullEvent::Take>();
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
  it->second->request_cancel();
  s.signal();
  return true;
}
bool Bridge::close_request(RequestId id) noexcept {
  auto owner = state_;
  auto& s = *owner;
  std::unique_lock lock(s.mutex);
  auto it = s.exchanges.find(id.value);
  if(it == s.exchanges.end()) return true;
  auto x = it->second;
  if(s.owner == std::this_thread::get_id() && !x->settled()) return false;
  x->request_cancel();
  s.signal();
  s.cv.wait(lock, [&] { return x->settled(); });
  if(x->borrowed()) std::terminate();
  // A concurrent reader holds its own shared pin; keep its terminal until
  // Take, but release capacity immediately if there is no waiting caller.
  if(!x->waiter()) s.exchanges.erase(id.value);
  s.signal();
  return true;
}
bool Bridge::retire(PoolId id) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  auto it = s.pools.find(id.value);
  if(it == s.pools.end()) return false;
  it->second.phase.advance<PoolPhase::Event::Retire>();
  s.signal();
  return true;
}
}
