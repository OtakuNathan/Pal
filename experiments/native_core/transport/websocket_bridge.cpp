#if defined(PAL_NATIVE_REQUIRE_WEBSOCKET_NOEXCEPT) && defined(__cpp_exceptions)
#error "WebSocket transport must compile with exceptions disabled"
#endif
#include "websocket_bridge.hpp"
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
struct Bridge::State {
  struct Entry final : Receiver, std::enable_shared_from_this<Entry> {
    State& owner;
    std::optional<Connect> config;
    std::unique_ptr<Connection> socket;
    std::optional<Action> action;
    std::optional<Result> result;
    bool waiter = false, borrowed = false, cancelled = false, detached = false;
    Entry(State& s, Connect c) : owner(s), config(std::move(c)) {}
    void resume(Result&& value) noexcept override {
      std::lock_guard lock(owner.mutex);
      borrowed = false;
      result.emplace(std::move(value));
      owner.cv.notify_all();
      owner.signal();
    }
  };
  const std::size_t capacity;
  std::mutex mutex;
  std::condition_variable cv;
  std::map<std::uint64_t, std::shared_ptr<Entry>> entries;
  std::uint64_t next_id = 1;
  uv_loop_t* loop = nullptr;
  uv_async_t wake{};
  std::thread::id thread;
  bool ready = false, accepting = false, initialized = false;
  explicit State(std::size_t n) : capacity(n) {}
  void signal() noexcept {
    if(initialized) (void)uv_async_send(&wake);
  }
  void detach(Entry& e) noexcept {
    if(e.detached) return;
    if(e.socket) {
      e.socket->shutdown();
      e.socket.reset();
    }
    e.config.reset();
    e.action.reset();
    e.detached = true;
    if(e.waiter && !e.borrowed && !e.result) e.result.emplace(Cancelled{});
    cv.notify_all();
  }
  void process() noexcept {
    std::lock_guard lock(mutex);
    for(auto& [id, p] : entries) {
      auto& e = *p;
      if(e.cancelled) {
        detach(e);
        continue;
      }
      if(!e.action || e.borrowed || e.result) continue;
      auto action = std::move(*e.action);
      e.action.reset();
      if(!e.socket) {
        if(std::holds_alternative<Probe>(action)) {
          e.result.emplace(Available{false});
          cv.notify_all();
          continue;
        }
        if(!std::holds_alternative<Open>(action) || !e.config) {
          e.result.emplace(unavailable());
          cv.notify_all();
          continue;
        }
        auto created = Connection::create(*loop, std::move(*e.config));
        e.config.reset();
        if(auto* refused = std::get_if<InitFailure>(&created)) {
          e.result.emplace(Failure{http::FailureKind::unavailable, Extent::not_connected, refused->system});
          cv.notify_all();
          continue;
        }
        e.socket = std::move(std::get<std::unique_ptr<Connection>>(created));
      }
      auto status = e.socket->submit(std::move(action), ReceiverPin(p));
      if(status == Admission::queued) e.borrowed = true;
      else {
        e.result.emplace(unavailable(http::FailureKind::internal));
        cv.notify_all();
      }
    }
  }
};
Bridge::Bridge(std::size_t capacity) : state_(std::make_unique<State>(capacity)) {}
Bridge::~Bridge() = default;
bool Bridge::attach(uv_loop_s& loop) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  s.loop = &loop;
  s.thread = std::this_thread::get_id();
  s.ready = true;
  if(!s.capacity || uv_async_init(&loop, &s.wake, [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->process(); })) {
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
  s.ready = true;
  for(auto& [id, e] : s.entries) {
    e->cancelled = true;
    s.detach(*e);
  }
  if(s.initialized) {
    s.initialized = false;
    uv_close(reinterpret_cast<uv_handle_t*>(&s.wake), nullptr);
  }
  s.cv.notify_all();
}
bool Bridge::await_ready() noexcept {
  auto& s = *state_;
  std::unique_lock lock(s.mutex);
  return s.cv.wait_for(lock, std::chrono::seconds(3), [&] { return s.ready; }) && s.accepting;
}
std::optional<ConnectionId> Bridge::stage(Connect config) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  if(!s.accepting || s.entries.size() >= s.capacity || !s.next_id) return {};
  auto entry = std::shared_ptr<State::Entry>(new(std::nothrow) State::Entry(s, std::move(config)));
  if(!entry) return {};
  auto id = s.next_id;
  if(!s.entries.emplace(id, std::move(entry)).second) return {};
  ++s.next_id;
  return ConnectionId{id};
}
Result Bridge::perform(ConnectionId id, Action action) noexcept {
  auto& s = *state_;
  std::unique_lock lock(s.mutex);
  auto it = s.entries.find(id.value);
  if(it == s.entries.end() || s.thread == std::this_thread::get_id() || it->second->waiter) return unavailable();
  auto e = it->second;
  if(e->cancelled || e->detached || !s.accepting) return Cancelled{};
  e->waiter = true;
  e->action.emplace(std::move(action));
  s.signal();
  s.cv.wait(lock, [&] { return e->result.has_value(); });
  auto result = std::move(*e->result);
  e->result.reset();
  e->waiter = false;
  s.cv.notify_all();
  return result;
}
bool Bridge::cancel(ConnectionId id) noexcept {
  auto& s = *state_;
  std::lock_guard lock(s.mutex);
  auto it = s.entries.find(id.value);
  if(it == s.entries.end()) return false;
  it->second->cancelled = true;
  s.signal();
  return true;
}
bool Bridge::close(ConnectionId id) noexcept {
  auto& s = *state_;
  std::unique_lock lock(s.mutex);
  auto it = s.entries.find(id.value);
  if(it == s.entries.end()) return true;
  if(s.thread == std::this_thread::get_id()) return false;
  auto e = it->second;
  e->cancelled = true;
  s.signal();
  s.cv.wait(lock, [&] { return e->detached && !e->borrowed; });
  s.entries.erase(id.value);
  return true;
}
}
