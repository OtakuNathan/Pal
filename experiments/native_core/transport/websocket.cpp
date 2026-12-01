#include "pal_native/websocket.hpp"
#include "curl_common.hpp"
#include "websocket_phase.hpp"
#include <curl/websockets.h>
#include <uv.h>
#include <array>
#include <charconv>
#include <limits>
#include <map>
#include <thread>
#include <utility>

namespace pal::native_v1::ws {
using namespace transport_detail;
using http::FailureKind;
struct Connection::State : std::enable_shared_from_this<State> {
  using Phase = phase_detail::ConnectionPhase::State;
  using Event = phase_detail::ConnectionPhase::Event;
  struct Poll {
    uv_poll_t handle{};
    State* owner;
    curl_socket_t fd;
  };
  uv_loop_t& loop;
  const std::thread::id owner = std::this_thread::get_id();
  Connect config;
  phase_detail::ConnectionPhase phase;
  CURLM* multi = nullptr;
  CURL* easy = nullptr;
  curl_slist* headers = nullptr;
  bool added = false, wake_ready = false, timer_ready = false, deadline_ready = false;
  uv_async_t wake{};
  uv_timer_t timer{}, deadline{};
  std::map<curl_socket_t, Poll*> polls;
  std::size_t handles = 0;
  std::shared_ptr<State> anchor;
  curl_socket_t socket = CURL_SOCKET_BAD;
  Receiver* receiver = nullptr;
  std::optional<Action> action;
  std::optional<Result> result;
  std::optional<Message> prefetched;
  std::optional<Result> terminal;
  std::optional<FailureKind> callback_failure;
  std::vector<http::Header> incoming;
  unsigned status = 0;
  std::size_t header_bytes = 0, sent = 0;
  bool action_started = false;
  std::string rejection_body, assembled;
  std::optional<MessageKind> assembled_kind;
  explicit State(uv_loop_t& l, Connect c) : loop(l), config(std::move(c)) {}
  ~State() {
    if(easy || multi || headers) std::terminate();
  }
  void notify() noexcept {
    if(wake_ready && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&wake))) (void)uv_async_send(&wake);
  }
  bool on_owner() const noexcept { return owner == std::this_thread::get_id(); }
  static void handle_closed(uv_handle_t* h) noexcept {
    auto& s = *static_cast<State*>(h->data);
    if(--s.handles == 0) { auto keep = std::move(s.anchor); }
  }
  static void poll_closed(uv_handle_t* h) noexcept {
    auto* p = static_cast<Poll*>(h->data);
    auto& s = *p->owner;
    delete p;
    if(--s.handles == 0) { auto keep = std::move(s.anchor); }
  }
  void remove_poll(curl_socket_t fd) noexcept {
    auto it = polls.find(fd);
    if(it == polls.end()) return;
    auto* p = it->second;
    polls.erase(it);
    (void)uv_poll_stop(&p->handle);
    uv_close(reinterpret_cast<uv_handle_t*>(&p->handle), poll_closed);
  }
  bool watch(curl_socket_t fd, int events) noexcept {
    try {
      auto it = polls.find(fd);
      if(it == polls.end()) {
        auto p = std::make_unique<Poll>();
        p->owner = this;
        p->fd = fd;
        auto [where, inserted] = polls.emplace(fd, p.get());
        if(!inserted) return false;
        if(uv_poll_init_socket(&loop, &p->handle, fd)) {
          polls.erase(where);
          return false;
        }
        p->handle.data = p.get();
        ++handles;
        (void)p.release();
        it = where;
      }
      return uv_poll_start(&it->second->handle, events, [](uv_poll_t* h, int status, int ev) noexcept {
               auto* p = static_cast<Poll*>(h->data);
               auto& s = *p->owner;
               if(s.phase.state() == Phase::Upgrading)
                 s.multi_action(p->fd, status < 0 ? CURL_CSELECT_ERR : ((ev & UV_READABLE ? CURL_CSELECT_IN : 0) | (ev & UV_WRITABLE ? CURL_CSELECT_OUT : 0)));
               else if(s.phase.state() == Phase::Open) {
                 (void)uv_poll_stop(h);
                 if(status < 0) s.fail(FailureKind::network, status);
                 else s.notify();
               }
             }) == 0;
    } catch(...) { return false; }
  }
  static int socket_cb(CURL*, curl_socket_t fd, int what, void* data, void*) noexcept {
    auto& s = *static_cast<State*>(data);
    if(what == CURL_POLL_REMOVE || what == CURL_POLL_NONE) {
      s.remove_poll(fd);
      return 0;
    }
    return s.watch(fd,
                   (what == CURL_POLL_IN || what == CURL_POLL_INOUT ? UV_READABLE : 0) | (what == CURL_POLL_OUT || what == CURL_POLL_INOUT ? UV_WRITABLE : 0))
               ? 0
               : -1;
  }
  static int timer_cb(CURLM*, long ms, void* data) noexcept {
    auto& s = *static_cast<State*>(data);
    if(ms < 0) return uv_timer_stop(&s.timer);
    return uv_timer_start(
        &s.timer, [](uv_timer_t* h) noexcept { static_cast<State*>(h->data)->multi_action(CURL_SOCKET_TIMEOUT, 0); }, static_cast<std::uint64_t>(ms), 0);
  }
  void initialize() {
    if(curl_init_status() != CURLE_OK) throw std::runtime_error("curl init");
    auto* info = curl_version_info(CURLVERSION_NOW);
    if(!info || !(info->features & CURL_VERSION_ASYNCHDNS) || !info->ssl_version || !std::string_view(info->ssl_version).starts_with("OpenSSL/"))
      throw std::runtime_error("WebSocket requires asynchronous DNS and OpenSSL");
    anchor = shared_from_this();
    if(uv_async_init(&loop, &wake, [](uv_async_t* h) noexcept { static_cast<State*>(h->data)->pump(); })) {
      anchor.reset();
      throw std::runtime_error("async init");
    }
    wake_ready = true;
    wake.data = this;
    ++handles;
    if(uv_timer_init(&loop, &timer)) {
      close_handles();
      throw std::runtime_error("timer init");
    }
    timer_ready = true;
    timer.data = this;
    ++handles;
    if(uv_timer_init(&loop, &deadline)) {
      close_handles();
      throw std::runtime_error("deadline init");
    }
    deadline_ready = true;
    deadline.data = this;
    ++handles;
  }
  void close_handles() noexcept {
    if(wake_ready && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&wake))) uv_close(reinterpret_cast<uv_handle_t*>(&wake), handle_closed);
    if(timer_ready && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&timer))) uv_close(reinterpret_cast<uv_handle_t*>(&timer), handle_closed);
    if(deadline_ready && !uv_is_closing(reinterpret_cast<uv_handle_t*>(&deadline))) uv_close(reinterpret_cast<uv_handle_t*>(&deadline), handle_closed);
  }
  [[nodiscard]] bool detach() noexcept {
    // The generated total relation closes admission before physical
    // detach effects. Do not re-enter dispatch from any I/O callback.
    const bool transitioned = phase.dispatch<Event::Detach>();
    while(!polls.empty()) remove_poll(polls.begin()->first);
    if(timer_ready) (void)uv_timer_stop(&timer);
    if(deadline_ready) (void)uv_timer_stop(&deadline);
    if(added) {
      (void)curl_multi_remove_handle(multi, easy);
      added = false;
    }
    if(easy) {
      curl_easy_cleanup(easy);
      easy = nullptr;
    }
    if(multi) {
      curl_multi_cleanup(multi);
      multi = nullptr;
    }
    curl_slist_free_all(headers);
    headers = nullptr;
    socket = CURL_SOCKET_BAD;
    while(!polls.empty()) remove_poll(polls.begin()->first);
    if(timer_ready) (void)uv_timer_stop(&timer);
    return transitioned;
  }
  void finish(Result value) noexcept {
    if(!receiver || result) return;
    if(deadline_ready) (void)uv_timer_stop(&deadline);
    result.emplace(std::move(value));
    action.reset();
    action_started = false;
    notify();
  }
  void fail(FailureKind kind, int code = 0) noexcept {
    auto extent =
        phase.state() == Phase::Open ? (action && std::holds_alternative<Send>(*action) ? Extent::send_uncertain : Extent::connected) : Extent::not_connected;
    Failure f{kind, extent, code};
    if(!detach()) f.kind = FailureKind::internal;
    terminal = f;
    finish(f);
  }
  static size_t header_cb(char* ptr, size_t size, size_t count, void* data) noexcept {
    auto& s = *static_cast<State*>(data);
    if(size && count > std::numeric_limits<size_t>::max() / size) return 0;
    size_t n = size * count;
    try {
      if(n > 65536 - s.header_bytes) {
        s.callback_failure = FailureKind::limit;
        return 0;
      }
      s.header_bytes += n;
      auto line = trim(std::string_view(ptr, n));
      if(line.starts_with("HTTP/")) {
        auto p = line.find(' ');
        if(p == line.npos || line.size() < p + 4) return 0;
        auto rc = std::from_chars(line.data() + p + 1, line.data() + p + 4, s.status);
        if(rc.ec != std::errc{} || rc.ptr != line.data() + p + 4) return 0;
        s.incoming.clear();
        s.rejection_body.clear();
      } else if(!line.empty()) {
        auto colon = line.find(':');
        if(colon != line.npos) s.incoming.push_back({std::string(line.substr(0, colon)), std::string(trim(line.substr(colon + 1)))});
      }
      return n;
    } catch(...) {
      s.callback_failure = FailureKind::internal;
      return 0;
    }
  }
  static size_t body_cb(char* ptr, size_t size, size_t count, void* data) noexcept {
    auto& s = *static_cast<State*>(data);
    if(size && count > std::numeric_limits<size_t>::max() / size) return 0;
    auto n = size * count;
    try {
      if(n > std::min<std::size_t>(s.config.max_message_bytes, 1024 * 1024) - s.rejection_body.size()) {
        s.callback_failure = FailureKind::limit;
        return 0;
      }
      s.rejection_body.append(ptr, n);
      return n;
    } catch(...) {
      s.callback_failure = FailureKind::internal;
      return 0;
    }
  }
  bool configure() {
    multi = curl_multi_init();
    easy = curl_easy_init();
    if(!multi || !easy) return false;
    for(auto const& h : config.headers) {
      auto line = h.name + (h.value.empty() ? ";" : ": " + h.value);
      auto* list = curl_slist_append(headers, line.c_str());
      if(!list) return false;
      headers = list;
    }
    auto set = [&](CURLoption op, auto value) { return curl_easy_setopt(easy, op, value) == CURLE_OK; };
    if(!set(CURLOPT_URL, config.url.c_str()) || !set(CURLOPT_CONNECT_ONLY, 2L) || !set(CURLOPT_PROTOCOLS_STR, "ws,wss") || !set(CURLOPT_FOLLOWLOCATION, 0L) ||
       !set(CURLOPT_SSL_VERIFYPEER, 1L) || !set(CURLOPT_SSL_VERIFYHOST, 2L) || !set(CURLOPT_NOSIGNAL, 1L) ||
       !set(CURLOPT_TIMEOUT_MS, static_cast<long>(config.timeout_ms)) || !set(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L) || !set(CURLOPT_HTTPHEADER, headers) ||
       !set(CURLOPT_HEADERFUNCTION, header_cb) || !set(CURLOPT_HEADERDATA, this) || !set(CURLOPT_WRITEFUNCTION, body_cb) || !set(CURLOPT_WRITEDATA, this))
      return false;
    if(config.ca_bundle && !set(CURLOPT_CAINFO, config.ca_bundle->c_str())) return false;
    if(config.proxy == http::ProxyPolicy::direct && !set(CURLOPT_PROXY, "")) return false;
    return curl_multi_setopt(multi, CURLMOPT_SOCKETFUNCTION, socket_cb) == CURLM_OK && curl_multi_setopt(multi, CURLMOPT_SOCKETDATA, this) == CURLM_OK &&
           curl_multi_setopt(multi, CURLMOPT_TIMERFUNCTION, timer_cb) == CURLM_OK && curl_multi_setopt(multi, CURLMOPT_TIMERDATA, this) == CURLM_OK;
  }
  void begin_open() noexcept {
    if(phase.state() != Phase::Fresh) {
      finish(Failure{FailureKind::invalid_request, Extent::not_connected});
      return;
    }
    try {
      if(!config.timeout_ms || !config.max_message_bytes || !valid_url(config.url, true) ||
         !std::all_of(config.headers.begin(), config.headers.end(), [](auto const& h) { return token(h.name) && clean(h.value); })) {
        fail(FailureKind::invalid_request);
        return;
      }
      if(!phase.dispatch<Event::Begin>()) {
        fail(FailureKind::internal);
        return;
      }
      if(!configure()) {
        fail(FailureKind::unavailable);
        return;
      }
      if(curl_multi_add_handle(multi, easy) != CURLM_OK) {
        (void)curl_multi_remove_handle(multi, easy);
        fail(FailureKind::unavailable);
        return;
      }
      added = true;
    } catch(...) { fail(FailureKind::internal); }
  }
  void multi_action(curl_socket_t fd, int bits) noexcept {
    if(phase.state() != Phase::Upgrading) return;
    int running = 0;
    auto rc = curl_multi_socket_action(multi, fd, bits, &running);
    if(rc != CURLM_OK) {
      fail(FailureKind::network, static_cast<int>(rc));
      return;
    }
    int left = 0;
    while(auto* msg = curl_multi_info_read(multi, &left)) {
      if(msg->msg != CURLMSG_DONE) continue;
      auto code = msg->data.result;
      bool active_socket = false;
      if(code == CURLE_OK && status == 101) active_socket = curl_easy_getinfo(easy, CURLINFO_ACTIVESOCKET, &socket) == CURLE_OK && socket != CURL_SOCKET_BAD;
      if(phase.dispatch(phase_detail::ConnectionPhase::UpgradeEvidence{code == CURLE_OK, status, active_socket, added})) {
        // Keep the connect-only easy handle added to multi for its
        // entire connection lifetime. The handshake poll is retired.
        while(!polls.empty()) remove_poll(polls.begin()->first);
        (void)uv_timer_stop(&timer);
        finish(Opened{std::move(incoming)});
        return;
      }
      if(status >= 200 && status != 101 && !callback_failure) {
        auto rejected = Rejected{status, std::move(incoming), std::move(rejection_body), code == CURLE_OK};
        if(!detach()) finish(Failure{FailureKind::internal, Extent::not_connected});
        else finish(std::move(rejected));
        return;
      }
      fail(callback_failure.value_or(code == CURLE_OPERATION_TIMEDOUT ? FailureKind::timeout : FailureKind::network), static_cast<int>(code));
      return;
    }
  }
  bool set_deadline(std::uint32_t ms) noexcept {
    return ms && uv_timer_start(&deadline, [](uv_timer_t* h) noexcept { static_cast<State*>(h->data)->fail(FailureKind::timeout); }, ms, 0) == 0;
  }
  void drive_send() noexcept {
    auto const& m = std::get<Send>(*action).message;
    size_t n = 0;
    auto rc = curl_ws_send(easy, m.bytes.data() + sent, m.bytes.size() - sent, &n, 0, m.kind == MessageKind::text ? CURLWS_TEXT : CURLWS_BINARY);
    if(n > m.bytes.size() - sent) {
      fail(FailureKind::protocol);
      return;
    }
    sent += n;
    if(rc == CURLE_OK && sent == m.bytes.size()) {
      finish(Sent{});
      notify();
      return;
    }
    if(rc != CURLE_OK && rc != CURLE_AGAIN) {
      fail(FailureKind::network, static_cast<int>(rc));
      return;
    }
    if(!watch(socket, UV_WRITABLE)) fail(FailureKind::internal);
  }
  void peer_closed(std::string_view payload) noexcept {
    Closed value;
    try {
      if(payload.size() >= 2) {
        value.code = (static_cast<unsigned char>(payload[0]) << 8) | static_cast<unsigned char>(payload[1]);
        value.reason = payload.substr(2);
        if(!utf8(value.reason)) {
          fail(FailureKind::protocol);
          return;
        }
      } else if(!payload.empty()) {
        fail(FailureKind::protocol);
        return;
      }
      // One nonblocking close echo. Detachment is the authoritative
      // local terminal even if the peer cannot receive the echo.
      size_t n = 0;
      (void)curl_ws_send(easy, payload.data(), payload.size(), &n, 0, CURLWS_CLOSE);
      if(!detach()) {
        fail(FailureKind::internal);
        return;
      }
      terminal.emplace(Closed{value.code, std::move(value.reason)});
      if(receiver && action && std::holds_alternative<Receive>(*action)) {
        finish(std::move(*terminal));
        terminal.reset();
      }
    } catch(...) { fail(FailureKind::internal); }
  }
  void drive_read() noexcept {
    if(prefetched) return;
    try {
      std::array<char, 16384> buffer;
      // Bound work per event-loop tick, including ping/pong traffic.
      for(unsigned i = 0; i < 8; ++i) {
        size_t n = 0;
        const curl_ws_frame* meta = nullptr;
        auto rc = curl_ws_recv(easy, buffer.data(), buffer.size(), &n, &meta);
        if(rc == CURLE_AGAIN) {
          if(!watch(socket, UV_READABLE)) fail(FailureKind::internal);
          return;
        }
        if(rc == CURLE_GOT_NOTHING) {
          if(!detach()) {
            fail(FailureKind::internal);
            return;
          }
          terminal.emplace(Closed{});
          if(receiver && action && std::holds_alternative<Receive>(*action)) finish(Closed{});
          return;
        }
        if(rc != CURLE_OK || !meta || n > buffer.size() || meta->bytesleft < 0) {
          fail(FailureKind::network, static_cast<int>(rc));
          return;
        }
        auto flags = meta->flags;
        bool frame_end = meta->bytesleft == 0;
        if(flags & CURLWS_CLOSE) {
          if(!frame_end || meta->offset != 0 || n > 125) {
            fail(FailureKind::protocol);
            return;
          }
          peer_closed({buffer.data(), n});
          return;
        }
        if(flags & (CURLWS_PING | CURLWS_PONG)) continue; // libcurl handles automatic pong.
        auto kind = (flags & CURLWS_TEXT) ? MessageKind::text : MessageKind::binary;
        if(!(flags & (CURLWS_TEXT | CURLWS_BINARY)) || (assembled_kind && *assembled_kind != kind)) {
          fail(FailureKind::protocol);
          return;
        }
        if(!assembled_kind) assembled_kind = kind;
        if(n > config.max_message_bytes - assembled.size() || static_cast<std::uint64_t>(meta->bytesleft) > config.max_message_bytes - assembled.size() - n) {
          fail(FailureKind::limit);
          return;
        }
        assembled.append(buffer.data(), n);
        if(frame_end && !(flags & CURLWS_CONT)) {
          if(kind == MessageKind::text && !utf8(assembled)) {
            fail(FailureKind::protocol);
            return;
          }
          Message m{kind, std::move(assembled)};
          assembled.clear();
          assembled_kind.reset();
          if(receiver && action && std::holds_alternative<Receive>(*action)) {
            finish(std::move(m));
            notify();
          } else prefetched.emplace(std::move(m));
          return;
        }
      }
      notify();
    } catch(...) { fail(FailureKind::internal); }
  }
  void pump() noexcept {
    // Never deliver a receiver on libcurl's socket/header callback stack.
    if(result) {
      auto value = std::move(*result);
      result.reset();
      auto* r = std::exchange(receiver, nullptr);
      r->resume(std::move(value));
    }
    if(phase.state() == Phase::Stopping) {
      close_handles();
      return;
    }
    if(action && !action_started) {
      action_started = true;
      if(std::holds_alternative<Open>(*action)) {
        begin_open();
        return;
      }
      if(std::holds_alternative<Probe>(*action)) {
        finish(Available{phase.state() == Phase::Open});
        notify();
        return;
      }
      if(phase.state() != Phase::Open) {
        if(terminal) {
          finish(std::move(*terminal));
          terminal.reset();
        } else finish(Failure{FailureKind::closed, Extent::not_connected});
        return;
      }
      if(auto* s = std::get_if<Send>(&*action)) {
        if(s->message.bytes.size() > config.max_message_bytes || (s->message.kind == MessageKind::text && !utf8(s->message.bytes)) || !s->timeout_ms) {
          finish(Failure{FailureKind::invalid_request, Extent::connected});
          return;
        }
        sent = 0;
        if(!set_deadline(s->timeout_ms)) {
          fail(FailureKind::internal);
          return;
        }
      } else if(auto* r = std::get_if<Receive>(&*action)) {
        if(prefetched) {
          finish(std::move(*prefetched));
          prefetched.reset();
          notify();
          return;
        }
        if(!r->timeout_ms) {
          finish(Failure{FailureKind::invalid_request, Extent::connected});
          return;
        }
        if(!set_deadline(r->timeout_ms)) {
          fail(FailureKind::internal);
          return;
        }
      }
    }
    if(phase.state() == Phase::Open) {
      if(action && std::holds_alternative<Send>(*action)) drive_send();
      else if(!result) drive_read();
    }
  }
  void shutdown() noexcept {
    const bool was_open = phase.state() == Phase::Open;
    // The generated relation closes admission permanently. A repeated
    // Stop has no successor and is an idempotent shutdown request.
    if(!phase.dispatch<Event::Stop>()) return;
    if(was_open && (!action || !std::holds_alternative<Send>(*action))) {
      size_t n = 0;
      const char bytes[] = {3, static_cast<char>(232)};
      (void)curl_ws_send(easy, bytes, sizeof(bytes), &n, 0, CURLWS_CLOSE);
    }
    const bool detached = detach();
    if(receiver && !result) {
      if(detached) finish(Cancelled{});
      else finish(Failure{FailureKind::internal, Extent::not_connected});
    }
    if(receiver) notify();
    else close_handles();
  }
};
Connection::Connection(uv_loop_t& loop, Connect config) : state_(std::make_shared<State>(loop, std::move(config))) { state_->initialize(); }
Connection::~Connection() { shutdown(); }
Admission Connection::submit(Action action, Receiver& receiver) noexcept {
  auto& s = *state_;
  if(!s.on_owner() || s.phase.state() == State::Phase::Stopping) return Admission::closed;
  if(s.receiver) return Admission::busy;
  s.action.emplace(std::move(action));
  s.receiver = &receiver;
  s.action_started = false;
  s.notify();
  return Admission::queued;
}
void Connection::shutdown() noexcept {
  if(!state_->on_owner()) std::terminate();
  state_->shutdown();
}
}
