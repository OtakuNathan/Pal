#if defined(PAL_NATIVE_REQUIRE_WEBSOCKET_NOEXCEPT) && defined(__cpp_exceptions)
#error "WebSocket transport must compile with exceptions disabled"
#endif
#include "websocket_bridge.hpp"
#define SM_DEF "websocket_bridge_operation.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "websocket_bridge_entry.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "websocket_bridge_phase.inc"
#include "jacquard/machine.hpp"
#include <uv.h>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <new>
#include <thread>

namespace pal::native_v1::ws {
namespace {
Failure unavailable(http::FailureKind kind = http::FailureKind::closed) noexcept { return {kind, Extent::not_connected}; }
}
template <class Derived, class Definition> struct BridgeMachine : Definition::template Machine<Derived> {
  using Base = typename Definition::template Machine<Derived>;
  using State = typename Base::State;
  using Event = typename Base::Event;
  struct Rulebook {
    template <State F, Event E, State T> constexpr bool operator()(typename Base::template trans_t<F, E, T>, Derived&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rulebook, jacquard::allow_all, jacquard::ignore_illegal>;
  template <Event E> void advance() noexcept {
    if(!static_cast<Derived&>(*this).template dispatch<E>()) std::terminate();
  }
};
struct BridgeOperation final : BridgeMachine<BridgeOperation, jacquard::WebSocketBridgeOperation> {};
struct BridgeEntry final : BridgeMachine<BridgeEntry, jacquard::WebSocketBridgeEntry> {};
struct BridgePhase final : BridgeMachine<BridgePhase, jacquard::WebSocketBridgePhase> {};
static_assert(BridgeOperation::validate_rulebook());
static_assert(BridgeEntry::validate_rulebook());
static_assert(BridgePhase::validate_rulebook());

struct Bridge::State {
  using OpState = BridgeOperation::State;
  using OpEvent = BridgeOperation::Event;
  using EntryState = BridgeEntry::State;
  using EntryEvent = BridgeEntry::Event;
  using Phase = BridgePhase::State;
  using Event = BridgePhase::Event;
  struct Entry final : Receiver {
    // The registry, waiting caller and lower ReceiverPin own this record.
    // The bridge itself is pinned by a live caller or its wake handle.
    std::weak_ptr<State> owner;
    BridgeOperation operation;
    BridgeEntry lifecycle;
    std::optional<Connect> config;
    std::unique_ptr<Connection> socket;
    std::optional<Action> action;
    std::optional<Result> result;
    Entry(std::weak_ptr<State> s, Connect c) : owner(std::move(s)), config(std::move(c)) {}
    void cancelled() noexcept { lifecycle.advance<EntryEvent::Cancel>(); }
    void complete_queued(Result value) noexcept {
      if(operation.state() != OpState::Queued || result) std::terminate();
      action.reset();
      result.emplace(std::move(value));
      operation.advance<OpEvent::CompleteQueued>();
    }
    void resume(Result&& value) noexcept override {
      auto bridge = owner.lock();
      if(!bridge) return; // no caller or registry owner remains
      std::lock_guard lock(bridge->mutex);
      if(operation.state() != OpState::Lower || action || result) std::terminate();
      result.emplace(std::move(value));
      operation.advance<OpEvent::CompleteLower>();
      bridge->cv.notify_all();
      bridge->signal();
    }
  };
  const std::size_t capacity;
  std::mutex mutex;
  std::condition_variable cv;
  std::map<std::uint64_t, std::shared_ptr<Entry>> entries;
  std::uint64_t next_id = 1;
  uv_loop_t* loop = nullptr; // libuv owner ABI, valid until wake close joins
  uv_async_t wake{};
  std::thread::id thread;
  BridgePhase phase;
  std::shared_ptr<State> wake_anchor;
  explicit State(std::size_t n) : capacity(n) {}
  ~State() {
    if(phase.state() != Phase::Fresh && phase.state() != Phase::Joined) std::terminate();
  }
  void signal() noexcept {
    if(phase.state() == Phase::Open && uv_async_send(&wake)) std::terminate();
  }
  void detach(Entry& e) noexcept {
    if(e.lifecycle.state() == EntryState::Detached) return;
    if(e.lifecycle.state() != EntryState::CancelRequested) std::terminate();
    if(e.socket) {
      e.socket->shutdown();
      e.socket.reset();
    }
    e.config.reset();
    if(e.operation.state() == OpState::Queued) e.complete_queued(Cancelled{});
    else if(e.action) std::terminate();
    e.lifecycle.advance<EntryEvent::Detach>();
    cv.notify_all();
  }
  void process() noexcept {
    std::lock_guard lock(mutex);
    for(auto& [id, pin] : entries) {
      auto& e = *pin;
      if(e.lifecycle.state() != EntryState::Open) {
        detach(e);
        continue;
      }
      if(e.operation.state() != OpState::Queued) continue;
      if(!e.action || e.result) std::terminate();
      auto action = std::move(*e.action);
      e.action.reset();
      if(!e.socket) {
        if(std::holds_alternative<Probe>(action)) {
          e.complete_queued(Available{false});
          cv.notify_all();
          continue;
        }
        if(!std::holds_alternative<Open>(action) || !e.config) {
          e.complete_queued(unavailable());
          cv.notify_all();
          continue;
        }
        auto created = Connection::create(*loop, std::move(*e.config));
        e.config.reset();
        if(auto* refused = std::get_if<InitFailure>(&created)) {
          e.complete_queued(Failure{http::FailureKind::unavailable, Extent::not_connected, refused->system});
          cv.notify_all();
          continue;
        }
        e.socket = std::move(std::get<std::unique_ptr<Connection>>(created));
      }
      auto status = e.socket->submit(std::move(action), ReceiverPin(pin));
      if(status == Admission::queued) e.operation.advance<OpEvent::Borrow>();
      else {
        e.complete_queued(unavailable(http::FailureKind::internal));
        cv.notify_all();
      }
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
Bridge::Bridge(std::size_t capacity) : state_(std::make_shared<State>(capacity)) {}
Bridge::~Bridge() {
  std::lock_guard lock(state_->mutex);
  if(state_->phase.state() == State::Phase::Open) std::terminate();
}
bool Bridge::attach(uv_loop_s& loop) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  if(s.phase.state() != State::Phase::Fresh) return false;
  s.loop = &loop;
  s.thread = std::this_thread::get_id();
  if(!s.capacity || uv_async_init(&loop, &s.wake, [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->process(); })) {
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
  auto phase = s.phase.state();
  if(phase == State::Phase::Closing || phase == State::Phase::Joined) return;
  s.phase.advance<State::Event::Stop>();
  for(auto& [id, e] : s.entries) {
    e->cancelled();
    s.detach(*e);
  }
  if(phase == State::Phase::Open) uv_close(reinterpret_cast<uv_handle_t*>(&s.wake), State::wake_closed);
  s.cv.notify_all();
}
bool Bridge::await_ready() noexcept {
  auto owner = state_;
  auto& s = *owner;
  std::unique_lock lock(s.mutex);
  return s.cv.wait_for(lock, std::chrono::seconds(3), [&] { return s.phase.state() != State::Phase::Fresh; }) && s.phase.state() == State::Phase::Open;
}
std::optional<ConnectionId> Bridge::stage(Connect config) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  if(s.phase.state() != State::Phase::Open || s.entries.size() >= s.capacity || !s.next_id) return {};
  auto entry = std::shared_ptr<State::Entry>(new(std::nothrow) State::Entry(state_, std::move(config)));
  if(!entry) return {};
  auto id = s.next_id;
  if(!s.entries.emplace(id, std::move(entry)).second) return {};
  ++s.next_id;
  return ConnectionId{id};
}
Result Bridge::perform(ConnectionId id, Action action) noexcept {
  auto owner = state_;
  auto& s = *owner;
  std::unique_lock lock(s.mutex);
  auto it = s.entries.find(id.value);
  if(it == s.entries.end() || s.thread == std::this_thread::get_id() || it->second->operation.state() != State::OpState::Idle) return unavailable();
  auto e = it->second;
  if(e->lifecycle.state() != State::EntryState::Open || s.phase.state() != State::Phase::Open) return Cancelled{};
  e->action.emplace(std::move(action));
  e->operation.advance<State::OpEvent::Queue>();
  s.signal();
  s.cv.wait(lock, [&] { return e->operation.state() == State::OpState::Ready; });
  if(!e->result) std::terminate();
  auto result = std::move(*e->result);
  e->result.reset();
  e->operation.advance<State::OpEvent::Take>();
  s.cv.notify_all();
  return result;
}
bool Bridge::cancel(ConnectionId id) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  auto it = s.entries.find(id.value);
  if(it == s.entries.end()) return false;
  it->second->cancelled();
  s.signal();
  return true;
}
bool Bridge::close(ConnectionId id) noexcept {
  auto owner = state_;
  auto& s = *owner;
  std::unique_lock lock(s.mutex);
  auto it = s.entries.find(id.value);
  if(it == s.entries.end()) return true;
  if(s.thread == std::this_thread::get_id()) return false;
  auto e = it->second;
  e->cancelled();
  s.signal();
  s.cv.wait(lock, [&] { return e->lifecycle.state() == State::EntryState::Detached && e->operation.state() != State::OpState::Lower; });
  if(e->operation.state() == State::OpState::Queued) std::terminate();
  s.entries.erase(id.value);
  return true;
}
}
