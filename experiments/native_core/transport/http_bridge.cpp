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
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <atomic>
#include <semaphore>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <map>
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
  using Executor = flux_foundry::uv_executor;
  using Task = flux_foundry::task_wrapper_sbo;
  template <class T> struct Receipt {
    std::binary_semaphore done{0};
    std::optional<T> value;
    void deliver(T result) noexcept {
      value.emplace(std::move(result));
      done.release();
    }
    T take() noexcept {
      done.acquire();
      return std::move(*value);
    }
  };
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
    // The registry and lower continuation retain the exchange lifetime.
    // All exchange mutation is on the owner loop; callers own only their
    // private blocking compatibility receipts.
    std::weak_ptr<State> owner;
    PoolId pool;
    ExchangePhase lifecycle;
    PullPhase pull;
    CancelPhase cancellation;
    std::optional<Request> request;
    std::optional<RequestId> native;
    std::optional<Observation> result;
    std::shared_ptr<Receipt<Observation>> next_receipt;
    std::vector<std::shared_ptr<Receipt<bool>>> close_receipts;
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
      if(!borrowed() || lifecycle.state() != ExchangeState::Active || result) std::terminate();
      if(cancellation.state() != Cancel::None && !terminal(v)) pull.advance<PullEvent::Suppress>();
      else publish(std::move(v));
      bridge->signal();
    }
  };
  // Sole owner during Open/Closing; the external status only publishes
  // the result of the generated bridge machine, never decides transitions.
  std::optional<Executor> executor;
  std::atomic<Phase> status{Phase::Fresh};
  std::atomic<bool> finalized{false};
  int ready_read = -1, ready_write = -1;
  struct Terminal {
    Observation value;
    std::atomic<bool> claimed{false};
    explicit Terminal(Observation v) : value(std::move(v)) {}
  };
  // Immutable index after the release publication. Each terminal body is
  // moved once by its winning consumer; no owner map is shared.
  std::map<std::uint64_t, std::unique_ptr<Terminal>> terminal_index;
  uv_loop_t* loop = nullptr; // libuv ABI, only valid through wake close join
  uv_async_t wake{};
  std::thread::id owner;
  std::map<std::uint64_t, PoolEntry> pools;
  std::map<std::uint64_t, std::shared_ptr<Exchange>> exchanges;
  const std::size_t max_pools, max_exchanges;
  std::uint64_t next_pool = 1, next_exchange = 1;
  BridgePhase phase;
  std::shared_ptr<State> wake_anchor;
  State(std::size_t p, std::size_t e) : max_pools(p), max_exchanges(e) {
    int ends[2];
    if(::pipe(ends) == 0) {
      ready_read = ends[0];
      ready_write = ends[1];
      if(::fcntl(ready_read, F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(ready_write, F_SETFD, FD_CLOEXEC) < 0) {
        ::close(std::exchange(ready_read, -1));
        ::close(std::exchange(ready_write, -1));
      }
    }
  }
  ~State() {
    if(phase.state() != Phase::Fresh && phase.state() != Phase::Joined) std::terminate();
    if(ready_read >= 0) ::close(ready_read);
    if(ready_write >= 0) ::close(ready_write);
  }
  void publish_phase() noexcept {
    status.store(phase.state(), std::memory_order_release);
    if(phase.state() != Phase::Fresh && ready_write >= 0) ::close(std::exchange(ready_write, -1));
  }
  bool on_owner() const noexcept { return owner == std::this_thread::get_id(); }
  void signal() noexcept {
    if((phase.state() == Phase::Open || phase.state() == Phase::Closing) && !finalized.load(std::memory_order_relaxed) && uv_async_send(&wake))
      std::terminate();
  }
  template <class T, class F> std::shared_ptr<Receipt<T>> enqueue(std::shared_ptr<State> keep, F fn) noexcept {
    auto current = status.load(std::memory_order_acquire);
    if(current != Phase::Open && current != Phase::Closing) return {};
    auto reply = std::make_shared<Receipt<T>>();
    Task task{[keep = std::move(keep), reply, fn = std::move(fn)]() mutable noexcept { fn(*keep, std::move(reply)); }};
    if(executor->try_dispatch_batch(&task, 1) != 1) return {};
    return reply;
  }
  Observation terminal_take(RequestId id) noexcept {
    auto it = terminal_index.find(id.value);
    if(it == terminal_index.end() || it->second->claimed.exchange(true, std::memory_order_acq_rel)) return unavailable(FailureKind::closed);
    return std::move(it->second->value);
  }
  bool terminal_close(RequestId id) noexcept {
    auto it = terminal_index.find(id.value);
    if(it != terminal_index.end()) (void)it->second->claimed.exchange(true, std::memory_order_acq_rel);
    return true;
  }
  void complete_waiters() noexcept {
    for(auto it = exchanges.begin(); it != exchanges.end();) {
      auto& x = *it->second;
      bool consumed = false;
      if(x.pull.state() == Pull::Ready && x.next_receipt) {
        if(!x.result) std::terminate();
        auto value = std::move(*x.result);
        x.result.reset();
        x.pull.advance<PullEvent::Take>();
        consumed = terminal(value);
        auto reply = std::move(x.next_receipt);
        reply->deliver(std::move(value));
      }
      if(x.settled() && !x.close_receipts.empty()) {
        for(auto& reply : x.close_receipts) reply->deliver(true);
        x.close_receipts.clear();
        consumed = true;
      }
      if(consumed) it = exchanges.erase(it);
      else ++it;
    }
  }
  void finalize_if_settled() noexcept {
    if(phase.state() != Phase::Closing || finalized.load(std::memory_order_relaxed)) return;
    for(auto const& [id, x] : exchanges)
      if(!x->settled()) return;
    complete_waiters();
    for(auto& [id, x] : exchanges) {
      if(!x->result || !terminal(*x->result) || x->borrowed() || x->next_receipt || !x->close_receipts.empty()) std::terminate();
      terminal_index.emplace(id, std::make_unique<Terminal>(std::move(*x->result)));
    }
    exchanges.clear();
    finalized.store(true, std::memory_order_release);
    finalized.notify_all();
    executor->close();
    uv_close(reinterpret_cast<uv_handle_t*>(&wake), State::wake_closed);
  }
  void settle(Exchange& x, Observation value) noexcept {
    if(!terminal(value) || x.borrowed()) std::terminate();
    x.publish(std::move(value));
  }
  void process() noexcept {
    if(finalized.load(std::memory_order_relaxed)) return;
    complete_waiters();
    if(phase.state() == Phase::Closing) {
      finalize_if_settled();
      return;
    }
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
    complete_waiters();
  }
  static void wake_closed(uv_handle_t* h) noexcept {
    auto& s = *static_cast<State*>(h->data);
    s.phase.advance<Event::Closed>();
    s.loop = nullptr;
    s.publish_phase();
    auto keep = std::move(s.wake_anchor);
  }
  std::optional<PoolId> open_pool(ProxyPolicy proxy, std::optional<std::string> ca) noexcept {
    if(phase.state() != Phase::Open || pools.size() >= max_pools || !next_pool) return {};
    auto id = next_pool;
    if(!pools.emplace(id, PoolEntry{proxy, std::move(ca), {}, nullptr}).second) return {};
    ++next_pool;
    return PoolId{id};
  }
  Admission submit(std::shared_ptr<State> keep, PoolId pool, Request r) noexcept {
    auto p = pools.find(pool.value);
    if(phase.state() != Phase::Open || p == pools.end() || p->second.retired()) return unavailable(FailureKind::closed);
    if(exchanges.size() >= max_exchanges || !next_exchange) return unavailable();
    auto exchange = std::shared_ptr<Exchange>(new(std::nothrow) Exchange(std::move(keep), pool, std::move(r)));
    if(!exchange) return unavailable(FailureKind::internal);
    auto id = next_exchange;
    if(!exchanges.emplace(id, std::move(exchange)).second) return unavailable(FailureKind::internal);
    ++next_exchange;
    signal();
    return RequestId{id};
  }
  void next(RequestId id, std::shared_ptr<Receipt<Observation>> reply) noexcept {
    if(finalized.load(std::memory_order_acquire)) {
      reply->deliver(terminal_take(id));
      return;
    }
    auto i = exchanges.find(id.value);
    if(i == exchanges.end() || i->second->waiter()) {
      reply->deliver(unavailable(FailureKind::closed));
      return;
    }
    auto& x = *i->second;
    x.pull.advance<PullEvent::Wait>();
    x.next_receipt = std::move(reply);
    complete_waiters();
    signal();
  }
  bool cancel(RequestId id) noexcept {
    if(finalized.load(std::memory_order_relaxed)) {
      auto i = terminal_index.find(id.value);
      return i != terminal_index.end() && !i->second->claimed.load(std::memory_order_acquire);
    }
    auto it = exchanges.find(id.value);
    if(it == exchanges.end()) return false;
    it->second->request_cancel();
    signal();
    return true;
  }
  void close_request(RequestId id, std::shared_ptr<Receipt<bool>> reply) noexcept {
    if(finalized.load(std::memory_order_acquire)) {
      reply->deliver(terminal_close(id));
      return;
    }
    auto it = exchanges.find(id.value);
    if(it == exchanges.end()) {
      reply->deliver(true);
      return;
    }
    it->second->request_cancel();
    it->second->close_receipts.push_back(std::move(reply));
    complete_waiters();
    signal();
  }
  bool retire(PoolId id) noexcept {
    auto it = pools.find(id.value);
    if(it == pools.end()) return false;
    it->second.phase.advance<PoolPhase::Event::Retire>();
    signal();
    return true;
  }
};
Bridge::Bridge(std::size_t p, std::size_t e) : state_(std::make_shared<State>(p, e)) {}
Bridge::~Bridge() {
  if(state_->status.load(std::memory_order_acquire) == State::Phase::Open) std::terminate();
}
bool Bridge::attach(uv_loop_s& loop) noexcept {
  auto& s = *state_;
  if(s.phase.state() != State::Phase::Fresh) return false;
  s.owner = std::this_thread::get_id();
  s.loop = &loop;
  if(!s.max_pools || !s.max_exchanges || s.ready_read < 0 ||
     uv_async_init(&loop, &s.wake, [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->process(); })) {
    s.phase.advance<State::Event::Refuse>();
    s.loop = nullptr;
    s.finalized.store(true, std::memory_order_release);
    s.finalized.notify_all();
    s.publish_phase();
    return false;
  }
  s.wake.data = &s;
  s.wake_anchor = state_;
  s.executor.emplace(std::nothrow, &loop, 4096, 32);
  if(s.executor->error()) {
    s.phase.advance<State::Event::Attach>();
    s.phase.advance<State::Event::Stop>();
    s.finalized.store(true, std::memory_order_release);
    s.finalized.notify_all();
    s.publish_phase();
    uv_close(reinterpret_cast<uv_handle_t*>(&s.wake), State::wake_closed);
    return false;
  }
  s.phase.advance<State::Event::Attach>();
  s.publish_phase();
  return true;
}
void Bridge::shutdown() noexcept {
  auto& s = *state_;
  auto previous = s.phase.state();
  if(previous == State::Phase::Closing || previous == State::Phase::Joined) return;
  s.phase.advance<State::Event::Stop>();
  if(previous == State::Phase::Fresh) {
    s.finalized.store(true, std::memory_order_release);
    s.finalized.notify_all();
    s.publish_phase();
    return;
  }
  s.publish_phase();
  for(auto& [id, x] : s.exchanges)
    if(!x->settled()) x->request_cancel();
  for(auto& [id, p] : s.pools)
    if(p.native) p.native->shutdown();
  for(auto& [id, x] : s.exchanges)
    if(!x->settled() && !x->borrowed()) s.settle(*x, Cancelled{});
  s.pools.clear();
  s.finalize_if_settled();
}
bool Bridge::await_ready() noexcept {
  auto& s = *state_;
  if(s.status.load(std::memory_order_acquire) == State::Phase::Fresh && s.ready_read >= 0) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    pollfd fd{s.ready_read, POLLIN, 0};
    for(;;) {
      auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
      if(remaining <= 0 || ::poll(&fd, 1, static_cast<int>(remaining)) >= 0 || errno != EINTR) break;
    }
  }
  return s.status.load(std::memory_order_acquire) == State::Phase::Open;
}
std::optional<PoolId> Bridge::open_pool(ProxyPolicy proxy, std::optional<std::string> ca) noexcept {
  auto s = state_;
  if(s->status.load(std::memory_order_acquire) != State::Phase::Open) return {};
  if(s->on_owner()) return s->open_pool(proxy, std::move(ca));
  auto reply = s->enqueue<std::optional<PoolId>>(
      s, [proxy, ca = std::move(ca)](State& owner, auto result) mutable noexcept { result->deliver(owner.open_pool(proxy, std::move(ca))); });
  return reply ? reply->take() : std::nullopt;
}
Admission Bridge::submit(PoolId pool, Request r) noexcept {
  auto s = state_;
  if(s->status.load(std::memory_order_acquire) != State::Phase::Open) return unavailable(FailureKind::closed);
  if(s->on_owner()) return s->submit(s, pool, std::move(r));
  auto reply = s->enqueue<Admission>(s, [keep = s, pool, request = std::move(r)](State& owner, auto result) mutable noexcept {
    result->deliver(owner.submit(std::move(keep), pool, std::move(request)));
  });
  return reply ? reply->take() : unavailable(s->status.load(std::memory_order_acquire) == State::Phase::Open ? FailureKind::unavailable : FailureKind::closed);
}
Observation Bridge::next(RequestId id) noexcept {
  auto s = state_;
  if(s->finalized.load(std::memory_order_acquire)) return s->terminal_take(id);
  auto status = s->status.load(std::memory_order_acquire);
  if(status == State::Phase::Joined) return s->finalized.load(std::memory_order_acquire) ? s->terminal_take(id) : unavailable(FailureKind::closed);
  if(status == State::Phase::Fresh || s->on_owner()) return unavailable(FailureKind::closed);
  auto reply = s->enqueue<Observation>(s, [id](State& owner, auto result) noexcept { owner.next(id, std::move(result)); });
  if(reply) return reply->take();
  if(s->status.load(std::memory_order_acquire) != State::Phase::Open) {
    s->finalized.wait(false, std::memory_order_acquire);
    return s->terminal_take(id);
  }
  return Failure{FailureKind::unavailable, SubmissionExtent::unknown};
}
bool Bridge::cancel(RequestId id) noexcept {
  auto s = state_;
  if(s->finalized.load(std::memory_order_acquire)) {
    auto i = s->terminal_index.find(id.value);
    return i != s->terminal_index.end() && !i->second->claimed.load(std::memory_order_acquire);
  }
  if(s->status.load(std::memory_order_acquire) == State::Phase::Fresh) return false;
  if(s->on_owner()) return s->cancel(id);
  auto reply = s->enqueue<bool>(s, [id](State& owner, auto result) noexcept { result->deliver(owner.cancel(id)); });
  if(reply) return reply->take();
  if(s->finalized.load(std::memory_order_acquire)) {
    auto i = s->terminal_index.find(id.value);
    return i != s->terminal_index.end() && !i->second->claimed.load(std::memory_order_acquire);
  }
  return false;
}
bool Bridge::close_request(RequestId id) noexcept {
  auto s = state_;
  if(s->finalized.load(std::memory_order_acquire)) return s->terminal_close(id);
  auto status = s->status.load(std::memory_order_acquire);
  if(status == State::Phase::Fresh) return true;
  if(status == State::Phase::Joined) return s->finalized.load(std::memory_order_acquire) ? s->terminal_close(id) : true;
  if(s->on_owner()) {
    auto it = s->exchanges.find(id.value);
    if(it == s->exchanges.end()) return true;
    if(!it->second->settled()) return false;
    s->exchanges.erase(it);
    return true;
  }
  auto reply = s->enqueue<bool>(s, [id](State& owner, auto result) noexcept { owner.close_request(id, std::move(result)); });
  if(reply) return reply->take();
  if(s->status.load(std::memory_order_acquire) != State::Phase::Open) {
    s->finalized.wait(false, std::memory_order_acquire);
    return s->terminal_close(id);
  }
  return false;
}
bool Bridge::retire(PoolId id) noexcept {
  auto s = state_;
  if(s->status.load(std::memory_order_acquire) != State::Phase::Open) return false;
  if(s->on_owner()) return s->retire(id);
  auto reply = s->enqueue<bool>(s, [id](State& owner, auto result) noexcept { result->deliver(owner.retire(id)); });
  return reply && reply->take();
}
}
