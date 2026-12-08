#include "local_socket.hpp"
#include "dialogue_ingress.hpp"
#include "../persistence/values.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include <array>
#include <filesystem>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

namespace pal::native_v1::bootstrap {
namespace {
using Json = ir::Json;
constexpr std::size_t max_peers = 8, max_wire = 16 * 1024 * 1024;
constexpr std::uint64_t write_timeout_ms = 5000;
bool configure_socket(int fd) noexcept {
  auto flags = ::fcntl(fd, F_GETFL);
  if(flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) || ::fcntl(fd, F_SETFD, FD_CLOEXEC)) return false;
#ifdef SO_NOSIGPIPE
  int enabled = 1;
  if(::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled))) return false;
#endif
  return true;
}
// One owner-local physical poll/timer join on backpressure; callbacks
// never invoke the dialogue owner. No blocking send or retry of a turn.
bool write_bytes(uv_loop_t* loop, int fd, std::vector<std::uint8_t> bytes) noexcept {
  std::size_t offset = 0;
  struct Wait {
    int status = 0;
    bool writable = false, timed_out = false;
    unsigned joined = 0;
  } wait;
  uv_poll_t poll{};
  uv_timer_t timer{};
  bool poll_init = false, timer_init = false;
  auto finish = [&] {
    bool ok = true;
    if(poll_init) {
      if(uv_poll_stop(&poll)) ok = false;
      uv_close(reinterpret_cast<uv_handle_t*>(&poll), [](uv_handle_t* h) { ++static_cast<Wait*>(h->data)->joined; });
    }
    if(timer_init) {
      if(uv_timer_stop(&timer)) ok = false;
      uv_close(reinterpret_cast<uv_handle_t*>(&timer), [](uv_handle_t* h) { ++static_cast<Wait*>(h->data)->joined; });
    }
    while(wait.joined != unsigned(poll_init) + unsigned(timer_init))
      if(!uv_run(loop, UV_RUN_ONCE) && wait.joined != unsigned(poll_init) + unsigned(timer_init)) std::terminate();
    return ok && offset == bytes.size();
  };
  while(offset < bytes.size()) {
#ifdef MSG_NOSIGNAL
    auto count = ::send(fd, bytes.data() + offset, bytes.size() - offset, MSG_NOSIGNAL);
#else
    auto count = ::send(fd, bytes.data() + offset, bytes.size() - offset, 0);
#endif
    if(count > 0) {
      offset += static_cast<std::size_t>(count);
      continue;
    }
    if(count < 0 && errno == EINTR) continue;
    if(count >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) break;
    if(!poll_init) {
      if(uv_poll_init(loop, &poll, fd)) break;
      poll_init = true;
      poll.data = &wait;
      if(uv_timer_init(loop, &timer)) break;
      timer_init = true;
      timer.data = &wait;
      if(uv_timer_start(&timer, [](uv_timer_t* h) { static_cast<Wait*>(h->data)->timed_out = true; }, write_timeout_ms, 0)) break;
    }
    wait.writable = false;
    if(uv_poll_start(&poll, UV_WRITABLE, [](uv_poll_t* h, int status, int) {
         auto* w = static_cast<Wait*>(h->data);
         w->status = status;
         w->writable = true;
         auto stopped = uv_poll_stop(h);
         if(stopped && !w->status) w->status = stopped;
       }))
      break;
    while(!wait.writable && !wait.timed_out)
      if(!uv_run(loop, UV_RUN_ONCE) && !wait.writable && !wait.timed_out) break;
    if(!wait.writable || wait.status || wait.timed_out) break;
  }
  return finish();
}
bool write_frame(uv_loop_t* loop, int fd, Json value) {
  auto packed = Json::to_msgpack(value);
  if(packed.empty() || packed.size() > max_wire) return false;
  auto count = packed.size();
  std::vector<std::uint8_t> wire;
  wire.reserve(count + 4);
  for(int shift = 24; shift >= 0; shift -= 8) wire.push_back(static_cast<std::uint8_t>(count >> shift));
  wire.insert(wire.end(), packed.begin(), packed.end());
  return write_bytes(loop, fd, std::move(wire));
}
struct Request {
  std::string id, text;
};
struct SessionReady {};
struct Refusal {
  std::string id;
};
struct Malformed {};
using Parsed = std::variant<Request, SessionReady, Refusal, Malformed>;
Parsed parse_frame(std::string bytes) {
  auto value = persistence::decode_value(persistence::Bytes(bytes.begin(), bytes.end()));
  if(!value.failure.ok() || !value.value.is_object()) return Malformed{};
  auto& object = value.value;
  auto type = object.find("type");
  if(type != object.end() && !type->is_string()) return Malformed{};
  if(type != object.end() && *type == "session_ready") return SessionReady{};
  auto id = object.find("request_id");
  if(id == object.end() || !id->is_string()) return Malformed{};
  auto request = id->get<std::string>();
  if(request.empty() || request.size() > 256 || request.find('\0') != request.npos || request.starts_with("task-notification:")) return Malformed{};
  auto text = object.find("text");
  auto attachments = object.find("attachments");
  if((type != object.end() && *type != "user_message" && *type != "slash_command") ||
     (attachments != object.end() && (!attachments->is_array() || !attachments->empty())) || text == object.end() || !text->is_string())
    return Refusal{std::move(request)};
  auto line = text->get<std::string>();
  if(line.size() > 1024 * 1024 || line.find('\0') != line.npos) return Refusal{std::move(request)};
  // The frame's type is transport metadata, never a control authority.
  // The resident classifies the normalized trusted human text.
  auto [start, size] = utf8::trim_extent(line);
  line = line.substr(start, size);
  return Request{std::move(request), std::move(line)};
}
struct Peer {
  int fd;
  std::uint64_t scope;
  DialogueIngress ingress;
  Peer(uv_loop_t* loop, int source, std::uint64_t id) : fd(source), scope(id), ingress(loop, InputFormat::frames) {}
  [[nodiscard]] bool close() noexcept {
    bool ok = ingress.close();
    if(fd >= 0) {
      if(::close(fd)) ok = false;
      fd = -1;
    }
    return ok;
  }
  ~Peer() {
    if(!close()) std::fputs("native socket peer cleanup failed\n", stderr);
  }
};
}
class LocalHumanSocket::Impl {
  // Listener readiness is the same Fresh/Reading/Paused/Failed/Closing/
  // Closed topology as local ingress; pause after notification and when
  // all slots occupied. Physical poll state is not a second authority.
  struct Phase final : jacquard::DialogueIngressPhase::Machine<Phase> {
    struct Rules {
      template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, Phase&) const noexcept { return true; }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
  };
  static_assert(Phase::validate_rulebook());
  using S = Phase::State;
  using E = Phase::Event;
  Phase phase_;
  uv_loop_t* loop_;
  int fd_ = -1;
  uv_poll_t poll_{};
  bool initialized_ = false, joined_ = false;
  bool path_owned_ = false, cleanup_ok_ = true;
  std::string path_;
  struct stat bound_{};
  std::array<std::unique_ptr<Peer>, max_peers> peers_{};
  std::size_t cursor_ = 0;
  std::uint64_t scope_ = 0, request_ = 0;
  std::optional<HumanReplyRoute> outstanding_;
  std::string external_id_;
  template <E event> void move() noexcept {
    if(!phase_.dispatch<event>()) std::terminate();
  }
  void fail() noexcept {
    if(phase_.state() == S::Reading && uv_poll_stop(&poll_)) std::terminate();
    if(phase_.state() != S::Failed) move<E::Fail>();
  }
  void arm() noexcept {
    if(uv_poll_start(&poll_, UV_READABLE, [](uv_poll_t* h, int status, int) {
         auto* self = static_cast<Impl*>(h->data);
         if(status < 0) {
           self->fail();
           return;
         }
         if(uv_poll_stop(h)) std::terminate();
         self->move<E::Pause>();
       }))
      fail();
  }
  void accept_ready() {
    if(phase_.state() != S::Paused) return;
    for(auto& slot : peers_) {
      if(slot) continue;
      int fd;
      do { fd = ::accept(fd_, nullptr, nullptr); } while(fd < 0 && errno == EINTR);
      if(fd < 0) {
        if(errno != EAGAIN && errno != EWOULDBLOCK) {
          fail();
          return;
        }
        move<E::Resume>();
        arm();
        return;
      }
      if(!configure_socket(fd)) {
        if(::close(fd)) cleanup_ok_ = false;
        std::fputs("native socket peer setup refused\n", stderr);
        continue;
      }
      if(++scope_ == 0) {
        if(::close(fd)) cleanup_ok_ = false;
        fail();
        return;
      }
      auto peer = std::make_unique<Peer>(loop_, fd, scope_);
      if(!peer->ingress.start(fd)) {
        std::fputs("native socket peer ingress refused\n", stderr);
        cleanup_ok_ = peer->close() && cleanup_ok_;
        continue;
      }
      slot = std::move(peer);
    }
  }
  void retire(std::size_t index) noexcept {
    if(peers_[index] && !peers_[index]->close()) {
      cleanup_ok_ = false;
      std::fputs("native socket peer cleanup failed\n", stderr);
    }
    peers_[index].reset();
  }

public:
  explicit Impl(uv_loop_t* loop) : loop_(loop) {}
  ~Impl() {
    if(!close()) std::fputs("native local socket cleanup failed\n", stderr);
  }
  bool start(std::string root) {
    if(phase_.state() != S::Fresh || !loop_) return false;
    std::error_code ec;
    root = std::filesystem::canonical(root, ec).string();
    struct stat directory{};
    // The private, user-owned root is the authorization boundary. No
    // exposure during bind/chmod even if the process has a permissive umask.
    if(ec || ::stat(root.c_str(), &directory) || !S_ISDIR(directory.st_mode) || directory.st_uid != ::geteuid() || (directory.st_mode & 0077)) {
      fail();
      return false;
    }
    path_ = root + "/pal.sock";
    sockaddr_un addr{};
    if(path_.size() >= sizeof(addr.sun_path)) {
      fail();
      return false;
    }
    addr.sun_family = AF_UNIX;
    std::copy(path_.begin(), path_.end(), addr.sun_path);
    fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if(fd_ < 0 || !configure_socket(fd_) || ::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) {
      fail();
      return false;
    }
    if(::lstat(path_.c_str(), &bound_) || !S_ISSOCK(bound_.st_mode) || bound_.st_uid != ::geteuid()) {
      fail();
      return false;
    }
    path_owned_ = true;
    if(::chmod(path_.c_str(), 0600) || ::listen(fd_, max_peers) || uv_poll_init(loop_, &poll_, fd_)) {
      fail();
      return false;
    }
    initialized_ = true;
    poll_.data = this;
    move<E::Start>();
    arm();
    return phase_.state() == S::Reading;
  }
  LocalSocketInput take() {
    if(phase_.state() != S::Reading && phase_.state() != S::Paused) return LocalSocketError::listener_failed;
    if(outstanding_) return LocalSocketError::listener_failed;
    accept_ready();
    if(phase_.state() == S::Failed) return LocalSocketError::listener_failed;
    bool again = false;
    for(std::size_t i = 0; i < max_peers; ++i) {
      auto index = (cursor_ + i) % max_peers;
      auto& peer = peers_[index];
      if(!peer) continue;
      // Bound administrative frames per peer per scan.
      for(unsigned budget = 0; budget < 16; ++budget) {
        auto frame = peer->ingress.take_frame();
        if(std::holds_alternative<InputPending>(frame)) break;
        if(auto* end = std::get_if<InputEnd>(&frame)) {
          if(*end == InputEnd::invalid) std::fputs("native socket malformed frame\n", stderr);
          retire(index);
          break;
        }
        if(budget == 15) again = true;
        auto parsed = parse_frame(std::get<std::string>(std::move(frame)));
        if(std::holds_alternative<SessionReady>(parsed)) continue;
        if(std::holds_alternative<Malformed>(parsed)) {
          std::fputs("native socket malformed request\n", stderr);
          retire(index);
          break;
        }
        if(auto* refused = std::get_if<Refusal>(&parsed)) {
          if(!write_frame(
                 loop_, peer->fd,
                 {{"type", "error"}, {"request_id", std::move(refused->id)}, {"error_text", "unsupported local human request"}, {"finish_reason", "error"}})) {
            std::fputs("native socket refusal delivery failed\n", stderr);
            retire(index);
            break;
          }
          continue;
        }
        auto request = std::get<Request>(std::move(parsed));
        if(++request_ == 0) {
          fail();
          return LocalSocketError::listener_failed;
        }
        HumanReplyRoute route{peer->scope, request_};
        outstanding_ = route;
        external_id_ = request.id;
        cursor_ = (index + 1) % max_peers;
        return LocalSocketMessage{{route, std::move(request.text)}, std::move(request.id)};
      }
    }
    // A peer may have retired, leaving a slot. Accept/rearm before waiting.
    accept_ready();
    if(phase_.state() == S::Failed) return LocalSocketError::listener_failed;
    if(phase_.state() == S::Paused && std::ranges::any_of(peers_, [](auto const& peer) { return !peer; })) again = true;
    return again ? LocalSocketError::again : LocalSocketError::pending;
  }
  bool deliver(HumanReplyRoute route, std::string id, std::vector<Json> frames) {
    if(!outstanding_ || route != *outstanding_ || id != external_id_) return false;
    outstanding_.reset();
    external_id_.clear();
    for(std::size_t index = 0; index < max_peers; ++index) {
      auto& peer = peers_[index];
      if(!peer || peer->scope != route.scope) continue;
      for(auto& frame : frames) {
        frame["request_id"] = id;
        if(!write_frame(loop_, peer->fd, std::move(frame))) {
          retire(index);
          return false;
        }
      }
      return true;
    }
    return false;
  }
  bool close() noexcept {
    if(phase_.state() == S::Closed) return true;
    move<E::Close>();
    if(initialized_) {
      if(uv_poll_stop(&poll_)) cleanup_ok_ = false;
      uv_close(reinterpret_cast<uv_handle_t*>(&poll_), [](uv_handle_t* handle) { static_cast<Impl*>(handle->data)->joined_ = true; });
      while(!joined_)
        if(!uv_run(loop_, UV_RUN_ONCE) && !joined_) std::terminate();
    }
    for(std::size_t index = 0; index < peers_.size(); ++index) retire(index);
    bool ok = !outstanding_ && cleanup_ok_;
    if(fd_ >= 0) {
      if(::close(fd_)) ok = false;
      fd_ = -1;
    }
    if(path_owned_) {
      struct stat current{};
      if(::lstat(path_.c_str(), &current)) {
        if(errno != ENOENT) ok = false;
      } else if(current.st_dev != bound_.st_dev || current.st_ino != bound_.st_ino || !S_ISSOCK(current.st_mode)) ok = false;
      else if(::unlink(path_.c_str())) ok = false;
      path_owned_ = false;
    }
    move<E::Joined>();
    return ok;
  }
};
LocalHumanSocket::LocalHumanSocket(uv_loop_t* loop) : impl_(std::make_unique<Impl>(loop)) {}
LocalHumanSocket::~LocalHumanSocket() = default;
bool LocalHumanSocket::start(std::string root) { return impl_->start(std::move(root)); }
LocalSocketInput LocalHumanSocket::take() { return impl_->take(); }
bool LocalHumanSocket::deliver(HumanReplyRoute route, std::string id, std::vector<Json> frames) {
  return impl_->deliver(route, std::move(id), std::move(frames));
}
bool LocalHumanSocket::close() noexcept { return impl_->close(); }
}
