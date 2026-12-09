#include <set>
#include "local_socket.hpp"
#include "dialogue_ingress.hpp"
#include "../control/command_lexer.hpp"
#include "../channel/hub_directory.hpp"
#include "../persistence/values.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include <array>
#include <filesystem>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#define SM_DEF "socket_outbox_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap {
namespace {
using Json = ir::Json;
constexpr std::size_t max_peers = 8, max_wire = 16 * 1024 * 1024, max_preview = 64 * 1024;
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
// MessagePack/length framing is owned by this adapter, not the
// dialogue owner. The terminal batch is bounded before admission.
using WireBatch = std::vector<std::uint8_t>;
enum class SocketProfile { human, configuration };
constexpr unsigned local_scope_bits = 48;
constexpr std::uint64_t local_scope_mask = (std::uint64_t{1} << local_scope_bits) - 1;
static_assert(channel::max_local_endpoints < (std::uint64_t{1} << (64 - local_scope_bits)));
std::variant<WireBatch, LocalDeliveryCode> encode_batch(SocketProfile profile, std::string request_id, std::vector<Json> frames) {
  constexpr std::size_t limit = max_wire + 64 * 1024;
  WireBatch wire;
  if(frames.empty()) return LocalDeliveryCode::invalid_frame;
  for(auto& frame : frames) {
    if(!frame.is_object()) return LocalDeliveryCode::invalid_frame;
    frame[profile == SocketProfile::human ? "request_id" : "id"] = request_id;
    auto packed = Json::to_msgpack(frame);
    auto count = packed.size();
    if(!count || count > max_wire || wire.size() > limit - (count + 4)) return LocalDeliveryCode::frame_limit;
    for(int shift = 24; shift >= 0; shift -= 8) wire.push_back(static_cast<std::uint8_t>(count >> shift));
    wire.insert(wire.end(), packed.begin(), packed.end());
  }
  return wire;
}
// Stable owner-local handles. Only byte progress and a typed delivery
// receipt cross the uv callbacks; they cannot invoke the business owner.
class SocketReplyOutbox {
  struct Phase final : jacquard::SocketOutboxPhase::Machine<Phase> {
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
  int fd_;
  uv_poll_t poll_{};
  uv_timer_t timer_{};
  bool poll_init_ = false, timer_init_ = false, polling_ = false, timing_ = false;
  unsigned joined_ = 0;
  bool close_ok_ = true;
  std::function<void()> close_wake_;
  WireBatch bytes_;
  std::size_t offset_ = 0;
  HumanReplyRoute route_{};
  LocalDeliveryKind kind_ = LocalDeliveryKind::terminal;
  std::size_t preview_bytes_ = 0;
  std::optional<LocalDeliveryReceipt> receipt_;

  template <E event> void move() noexcept {
    if(!phase_.dispatch<event>()) std::terminate();
  }
  int disarm() noexcept {
    int result = 0;
    if(polling_) {
      result = uv_poll_stop(&poll_);
      polling_ = false;
    }
    if(timing_) {
      auto code = uv_timer_stop(&timer_);
      if(!result) result = code;
      timing_ = false;
    }
    return result;
  }
  void finish(LocalDeliveryCode code, int system = 0) noexcept {
    if(phase_.state() != S::Writing) std::terminate();
    auto cleanup = disarm();
    if(code == LocalDeliveryCode::ok && cleanup) code = LocalDeliveryCode::cleanup;
    receipt_.emplace(LocalDeliveryReceipt{code, route_, offset_, bytes_.size(), system, cleanup, kind_, preview_bytes_});
    if(code == LocalDeliveryCode::ok) move<E::Deliver>();
    else move<E::Fail>();
  }
  void arm() noexcept {
    if(polling_ || phase_.state() != S::Writing) return;
    auto result = uv_poll_start(&poll_, UV_WRITABLE, [](uv_poll_t* handle, int status, int) {
      auto* self = static_cast<SocketReplyOutbox*>(handle->data);
      if(status < 0) self->finish(LocalDeliveryCode::io, status);
      else self->pump();
    });
    if(result) {
      finish(LocalDeliveryCode::setup, result);
      return;
    }
    polling_ = true;
  }
  void pump() noexcept {
    constexpr std::size_t slice = 64 * 1024;
    if(phase_.state() != S::Writing) std::terminate();
    // Bound syscall/byte work per callback; let the same loop service
    // other peers, input and FF receipts between write completions.
    for(unsigned budget = 0; budget < 4 && offset_ < bytes_.size(); ++budget) {
      auto size = std::min(slice, bytes_.size() - offset_);
#ifdef MSG_NOSIGNAL
      auto count = ::send(fd_, bytes_.data() + offset_, size, MSG_NOSIGNAL);
#else
      auto count = ::send(fd_, bytes_.data() + offset_, size, 0);
#endif
      if(count > 0) {
        offset_ += static_cast<std::size_t>(count);
        continue;
      }
      if(count < 0 && errno == EINTR) continue;
      if(count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
      finish(LocalDeliveryCode::io, count < 0 ? errno : EPIPE);
      return;
    }
    if(offset_ == bytes_.size()) finish(LocalDeliveryCode::ok);
    else arm();
  }

public:
  SocketReplyOutbox(uv_loop_t* loop, int fd) : loop_(loop), fd_(fd) {}
  SocketReplyOutbox(SocketReplyOutbox const&) = delete;
  ~SocketReplyOutbox() {
    if(!close()) std::fputs("native socket outbox cleanup failed\n", stderr);
  }
  bool start() noexcept {
    if(phase_.state() != S::Fresh || !loop_) return false;
    if(uv_poll_init(loop_, &poll_, fd_)) {
      move<E::Fail>();
      return false;
    }
    poll_init_ = true;
    poll_.data = this;
    if(uv_timer_init(loop_, &timer_)) {
      move<E::Fail>();
      return false;
    }
    timer_init_ = true;
    timer_.data = this;
    move<E::Start>();
    return true;
  }
  [[nodiscard]] bool available() const noexcept { return phase_.state() == S::Idle; }
  [[nodiscard]] bool pending() const noexcept { return phase_.state() == S::Writing || receipt_.has_value(); }
  LocalDeliveryAdmission begin(HumanReplyRoute route, WireBatch bytes, LocalDeliveryKind kind = LocalDeliveryKind::terminal) {
    if(!available()) return {LocalDeliveryCode::busy, route, 0, kind};
    if(!route.scope || !route.request || bytes.empty()) return {LocalDeliveryCode::invalid_frame, route, 0, kind};
    auto size = bytes.size();
    route_ = route;
    kind_ = kind;
    preview_bytes_ = 0;
    bytes_ = std::move(bytes);
    offset_ = 0;
    move<E::Accept>();
    // Even timer/poll failure is a physical failure receipt after local
    // admission, not an instruction to resubmit the human turn.
    auto result = uv_timer_start(
        &timer_, [](uv_timer_t* handle) { static_cast<SocketReplyOutbox*>(handle->data)->finish(LocalDeliveryCode::timeout); }, write_timeout_ms, 0);
    if(result) finish(LocalDeliveryCode::setup, result);
    else {
      timing_ = true;
      pump();
    }
    return {LocalDeliveryCode::ok, route, size, kind};
  }
  LocalDeliveryAdmission append_terminal(HumanReplyRoute route, WireBatch bytes) {
    // The current preview is part of the same physical byte sequence.
    // It may be sealed with one terminal batch, never a new request.
    if(phase_.state() != S::Writing || kind_ != LocalDeliveryKind::preview || route_ != route) return {LocalDeliveryCode::busy, route};
    if(bytes.empty() || bytes_.size() > max_preview || bytes.size() > max_wire + 64 * 1024) return {LocalDeliveryCode::frame_limit, route};
    auto size = bytes.size();
    preview_bytes_ = bytes_.size();
    bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
    kind_ = LocalDeliveryKind::terminal;
    pump();
    return {LocalDeliveryCode::ok, route, size};
  }
  bool receipt_ready() const noexcept { return receipt_.has_value(); }
  std::optional<LocalDeliveryReceipt> take() {
    if(!receipt_) return {};
    auto receipt = std::move(*receipt_);
    receipt_.reset();
    if(phase_.state() == S::Delivered) move<E::Take>();
    bytes_.clear();
    return receipt;
  }
  void begin_close(std::function<void()> wake = {}) noexcept {
    if(phase_.state() == S::Closed || phase_.state() == S::Closing) return;
    close_wake_ = std::move(wake);
    close_ok_ = !pending();
    move<E::Close>();
    if(disarm()) close_ok_ = false;
    auto closed = [](uv_handle_t* handle) {
      auto* self = static_cast<SocketReplyOutbox*>(handle->data);
      ++self->joined_;
      if(self->close_ready() && self->close_wake_) self->close_wake_();
    };
    if(poll_init_) uv_close(reinterpret_cast<uv_handle_t*>(&poll_), closed);
    if(timer_init_) uv_close(reinterpret_cast<uv_handle_t*>(&timer_), closed);
  }
  [[nodiscard]] bool close_ready() const noexcept {
    return phase_.state() == S::Closed || (phase_.state() == S::Closing && joined_ == unsigned(poll_init_) + unsigned(timer_init_));
  }
  [[nodiscard]] std::optional<bool> finish_close() noexcept {
    if(phase_.state() == S::Closed) return close_ok_;
    if(!close_ready()) return {};
    move<E::Joined>();
    close_wake_ = {};
    return close_ok_;
  }
  bool close() noexcept {
    begin_close();
    for(;;) {
      if(auto joined = finish_close()) return *joined;
      if(!uv_run(loop_, UV_RUN_ONCE) && !close_ready()) std::terminate();
    }
  }
};
struct Request {
  std::string id, text;
};
struct ConfigurationRequest {
  std::string id;
  ConfigurationQuery query;
  std::optional<model::cache_configuration::Patch> cache;
};
struct SessionReady {};
struct Refusal {
  std::string id;
  std::string message{};
};
struct Malformed {};
using Parsed = std::variant<Request, ConfigurationRequest, SessionReady, Refusal, Malformed>;
Parsed parse_human_frame(std::string bytes) {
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
Parsed parse_configuration_frame(std::string bytes) {
  auto value = persistence::decode_value(persistence::Bytes(bytes.begin(), bytes.end()));
  if(!value.failure.ok() || !value.value.is_object()) return Malformed{};
  auto& object = value.value;
  auto id = object.find("id");
  if(id == object.end() || !id->is_string()) return Malformed{};
  auto request = id->get<std::string>();
  if(request.empty() || request.size() > 256 || request.find('\0') != request.npos) return Malformed{};
  auto type = object.find("type"), method = object.find("method"), params = object.find("params");
  if(object.size() != 4 || type == object.end() || *type != "request" || method == object.end() || !method->is_string() || params == object.end() ||
     !params->is_object())
    return Refusal{std::move(request), "Invalid configuration request"};
  auto query = configuration_query(method->get_ref<std::string const&>());
  if(!query) return Refusal{std::move(request), "Unknown configuration operation"};
  if(*query == ConfigurationQuery::cache_inspect || *query == ConfigurationQuery::cache_configure) {
    namespace c = model::cache_configuration;
    c::Patch patch;
    if(*query == ConfigurationQuery::cache_inspect && !params->empty()) return Refusal{std::move(request), "inspect takes no arguments"};
    if(*query == ConfigurationQuery::cache_configure) {
      for(auto item = params->begin(); item != params->end(); ++item) {
        if(item.key() == "mode" && item->is_string()) {
          if(*item == "reminder") patch.mode = c::Mode::reminder;
          else if(*item == "keep-alive") patch.mode = c::Mode::keep_alive;
          else return Refusal{std::move(request), "Invalid cache policy"};
        } else if(item.key() == "enabled" && item->is_boolean()) patch.enabled = item->get<bool>();
        else if((item.key() == "lead_seconds" || item.key() == "min_prefix_tokens") && item->is_number_integer())
          (item.key() == "lead_seconds" ? patch.lead_seconds : patch.min_prefix_tokens) = item->dump();
        else return Refusal{std::move(request), "Invalid cache configuration field"};
      }
      if(patch.empty()) return Refusal{std::move(request), "configure requires at least one setting"};
    }
    return ConfigurationRequest{std::move(request), *query, std::move(patch)};
  }
  if(*query == ConfigurationQuery::memory_inspect && !params->empty()) {
    // This graph has one admitted passive storage provider, not a plugin
    // dispatch surface. Do not normalize unknown names into that provider.
    auto name = params->find("name");
    if(params->size() != 1 || name == params->end() || !name->is_string() || *name != "sqlite_vec_l3")
      return Refusal{std::move(request), "Unknown or invalid memory provider"};
    return ConfigurationRequest{std::move(request), *query, {}};
  }
  if(!params->empty())
    return Refusal{std::move(request), *query == ConfigurationQuery::identity_refresh ? "refresh takes no arguments" : "inspect takes no arguments"};
  return ConfigurationRequest{std::move(request), *query, {}};
}
using SocketInput = std::variant<LocalSocketMessage, LocalConfigurationMessage, LocalSocketError, LocalDeliveryAdmission, LocalDeliveryReceipt>;
struct Peer {
  int fd;
  std::uint64_t scope;
  DialogueIngress ingress;
  SocketReplyOutbox outbox;
  bool retire_after_output = false;
  std::optional<Parsed> deferred;
  std::optional<HumanImmediateControl> deferred_control;
  Peer(uv_loop_t* loop, int source, std::uint64_t id) : fd(source), scope(id), ingress(loop, InputFormat::frames), outbox(loop, source) {}
  void begin_close(std::function<void()> wake = {}) noexcept {
    outbox.begin_close(wake);
    ingress.begin_close(std::move(wake));
  }
  [[nodiscard]] bool close_ready() const noexcept { return outbox.close_ready() && ingress.close_ready(); }
  [[nodiscard]] std::optional<bool> finish_close() noexcept {
    if(closed_) return closed_;
    auto output = outbox.finish_close();
    auto input = ingress.finish_close();
    if(!output || !input) return {};
    bool ok = *output && *input;
    if(fd >= 0) {
      if(::close(fd)) ok = false;
      fd = -1;
    }
    closed_ = ok;
    return closed_;
  }
  [[nodiscard]] bool close() noexcept {
    begin_close();
    // Only detached/legacy destruction may drive the input loop here.
    bool ok = outbox.close();
    ok = ingress.close() && ok;
    auto joined = finish_close();
    return joined && *joined && ok;
  }
  std::optional<bool> closed_;
  ~Peer() {
    if(!close()) std::fputs("native socket peer cleanup failed\n", stderr);
  }
};
}
class LocalFramedSocket {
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
  const SocketProfile profile_;
  int fd_ = -1;
  uv_poll_t poll_{};
  bool initialized_ = false, joined_ = false;
  bool path_owned_ = false, cleanup_ok_ = true;
  std::string path_;
  struct stat bound_{};
  std::array<std::unique_ptr<Peer>, max_peers> peers_{}, retiring_{};
  std::function<void()> close_wake_;
  bool close_ok_ = true;
  std::size_t cursor_ = 0;
  std::uint64_t scope_ = 0, request_ = 0;
  std::optional<HumanReplyRoute> outstanding_;
  std::string external_id_;
  std::optional<HumanReplyRoute> immediate_route_;
  std::string immediate_id_;
  std::optional<HumanReplyRoute> side_route_;
  std::string side_id_;
  template <E event> void move() noexcept {
    if(!phase_.dispatch<event>()) std::terminate();
  }
  void fail() noexcept {
    if(phase_.state() == S::Reading && uv_poll_stop(&poll_)) std::terminate();
    if(phase_.state() != S::Failed) move<E::Fail>();
  }
  void arm() noexcept {
    if(uv_poll_start(&poll_, UV_READABLE, [](uv_poll_t* h, int status, int) {
         auto* self = static_cast<LocalFramedSocket*>(h->data);
         if(status < 0) {
           self->fail();
           return;
         }
         if(uv_poll_stop(h)) std::terminate();
         self->move<E::Pause>();
       }))
      fail();
  }
  [[nodiscard]] bool vacant() const noexcept {
    for(std::size_t i = 0; i < peers_.size(); ++i)
      if(!peers_[i] && !retiring_[i]) return true;
    return false;
  }
  [[nodiscard]] bool retired_ready() const noexcept {
    return std::ranges::any_of(retiring_, [](auto const& peer) { return peer && peer->close_ready(); });
  }
  void notify_close() noexcept {
    if(close_wake_) close_wake_();
  }
  void reap() noexcept {
    for(auto& peer : retiring_) {
      if(!peer) continue;
      auto receipt = peer->finish_close();
      if(!receipt) continue;
      if(!*receipt) {
        cleanup_ok_ = false;
        std::fputs("native socket peer cleanup failed\n", stderr);
      }
      peer.reset();
    }
  }
  void accept_ready() {
    if(phase_.state() != S::Paused) return;
    reap();
    for(std::size_t i = 0; i < peers_.size(); ++i) {
      auto& slot = peers_[i];
      if(slot || retiring_[i]) continue;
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
      if((scope_ & local_scope_mask) == local_scope_mask) {
        if(::close(fd)) cleanup_ok_ = false;
        fail();
        return;
      }
      auto peer = std::make_unique<Peer>(loop_, fd, ++scope_);
      if(!peer->ingress.start(fd) || !peer->outbox.start()) {
        std::fputs("native socket peer ingress/outbox refused\n", stderr);
        slot = std::move(peer);
        retire(i);
        continue;
      }
      slot = std::move(peer);
    }
  }
  Parsed parse(std::string bytes) {
    return profile_ == SocketProfile::human ? parse_human_frame(std::move(bytes)) : parse_configuration_frame(std::move(bytes));
  }
  void retire(std::size_t index) noexcept {
    if(!peers_[index]) return;
    if(retiring_[index]) std::terminate();
    retiring_[index] = std::move(peers_[index]);
    retiring_[index]->begin_close([this] { notify_close(); });
    // Immediate refusals may have no initialized handles.
    reap();
  }

public:
  explicit LocalFramedSocket(uv_loop_t* loop, SocketProfile profile, std::uint64_t slot = 0)
      : loop_(loop), profile_(profile), scope_(slot << local_scope_bits) {}
  ~LocalFramedSocket() {
    if(!close()) std::fputs("native local socket cleanup failed\n", stderr);
  }
  [[nodiscard]] bool fresh() const noexcept { return phase_.state() == S::Fresh; }
  bool start(std::string root, std::optional<std::string> binding = {}) {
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
    if(profile_ == SocketProfile::configuration) {
      persistence::Descriptor base(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
      if(!base.valid()) {
        fail();
        return false;
      }
      auto data = persistence::open_child(base.get(), "data", true);
      if(!data.failure.ok() || !data.value.valid()) {
        fail();
        return false;
      }
      auto control = persistence::open_child(data.value.get(), "control", true);
      if(!control.failure.ok() || !control.value.valid()) {
        fail();
        return false;
      }
      path_ = root + "/data/control/config.sock";
    } else {
      path_ = binding ? std::move(*binding) : root + "/pal.sock";
      if(!channel::local_binding(root, path_)) {
        fail();
        return false;
      }
    }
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
  std::optional<LocalDeliveryReceipt> take_delivery() {
    reap();
    for(std::size_t index = 0; index < max_peers; ++index) {
      auto& peer = peers_[index];
      if(!peer) continue;
      auto receipt = peer->outbox.take();
      if(!receipt) continue;
      if(receipt->code != LocalDeliveryCode::ok || peer->retire_after_output) retire(index);
      return receipt;
    }
    return {};
  }
  bool output_pending() const noexcept {
    return std::ranges::any_of(peers_, [](auto const& peer) { return peer && peer->outbox.pending(); });
  }
  LocalDeliveryAdmission enqueue(Peer& peer, HumanReplyRoute route, std::string id, std::vector<Json> frames) {
    auto packed = encode_batch(profile_, std::move(id), std::move(frames));
    if(auto* error = std::get_if<LocalDeliveryCode>(&packed)) return {*error, route};
    auto bytes = std::get<WireBatch>(std::move(packed));
    if(peer.outbox.available()) return peer.outbox.begin(route, std::move(bytes));
    return peer.outbox.append_terminal(route, std::move(bytes));
  }
  LocalDeliveryAdmission present_delta(HumanReplyRoute route, std::string text) {
    constexpr auto kind = LocalDeliveryKind::preview;
    auto* id = outstanding_ && route == *outstanding_ ? &external_id_ : side_route_ && route == *side_route_ ? &side_id_ : nullptr;
    if(!id) return {LocalDeliveryCode::wrong_route, route, 0, kind};
    if(text.empty() || text.size() > max_preview) return {LocalDeliveryCode::frame_limit, route, 0, kind};
    for(auto& peer : peers_) {
      if(!peer || peer->scope != route.scope) continue;
      if(!peer->outbox.available()) return {LocalDeliveryCode::busy, route, 0, kind};
      auto packed = encode_batch(profile_, *id, {{{"type", "text_delta"}, {"text", std::move(text)}}});
      if(auto* error = std::get_if<LocalDeliveryCode>(&packed)) return {*error, route, 0, kind};
      auto bytes = std::get<WireBatch>(std::move(packed));
      if(bytes.size() > max_preview) return {LocalDeliveryCode::frame_limit, route, 0, kind};
      return peer->outbox.begin(route, std::move(bytes), kind);
    }
    return {LocalDeliveryCode::wrong_route, route, 0, kind};
  }
  std::optional<LocalImmediateRequest> take_immediate(bool interrupt_allowed, bool side_allowed, HumanImmediateResolver const& resolver,
                                                      bool group_busy = false) {
    if((!group_busy && !outstanding_ && !side_route_) || immediate_route_) return {};
    accept_ready();
    if(phase_.state() == S::Failed) return {};
    auto eligible = [interrupt_allowed, side_allowed, this](HumanImmediateControl command) {
      if(command == HumanImmediateControl::interrupt) return interrupt_allowed;
      if(command == HumanImmediateControl::side_question) return side_allowed && !side_route_;
      return true;
    };
    for(std::size_t i = 0; i < max_peers; ++i) {
      auto index = (cursor_ + i) % max_peers;
      auto& peer = peers_[index];
      // Each active reply has an exclusive peer outbox. A deferred peer
      // head may become eligible at the next lifecycle boundary, but no
      // subsequent frame can overtake it.
      if(!peer || (outstanding_ && peer->scope == outstanding_->scope) || (side_route_ && peer->scope == side_route_->scope) || !peer->outbox.available())
        continue;
      // This is an eligibility hint only for the fixed immediate command
      // classes. Re-resolve the actual committed route before admission.
      if(peer->deferred && (!peer->deferred_control || !eligible(*peer->deferred_control))) continue;
      for(unsigned budget = 0; budget < 16; ++budget) {
        auto next = std::exchange(peer->deferred, {});
        peer->deferred_control.reset();
        if(!next) {
          auto frame = peer->ingress.take_frame();
          if(std::holds_alternative<InputPending>(frame)) break;
          if(auto* end = std::get_if<InputEnd>(&frame)) {
            if(*end == InputEnd::invalid) std::fputs("native socket malformed frame\n", stderr);
            retire(index);
            break;
          }
          next.emplace(parse(std::get<std::string>(std::move(frame))));
        }
        auto parsed = std::move(*next);
        if(std::holds_alternative<SessionReady>(parsed)) continue;
        auto* request = std::get_if<Request>(&parsed);
        auto command = request ? (resolver ? resolver(request->text) : human_immediate_candidate(request->text)) : std::nullopt;
        if(!request || !command || !eligible(*command)) {
          peer->deferred.emplace(std::move(parsed));
          peer->deferred_control = command;
          break;
        }
        if(++request_ == 0) {
          fail();
          return {};
        }
        HumanReplyRoute route{peer->scope, request_};
        if(*command == HumanImmediateControl::side_question) {
          side_route_ = route;
          side_id_ = request->id;
        } else {
          immediate_route_ = route;
          immediate_id_ = request->id;
        }
        cursor_ = (index + 1) % max_peers;
        return LocalImmediateRequest{{{route, std::move(request->text)}, std::move(request->id)}, *command};
      }
    }
    return {};
  }
  std::size_t buffered_messages() const {
    auto ordinary = [](Parsed const& parsed) {
      auto* request = std::get_if<Request>(&parsed);
      return request && !request->text.empty() && !control::slash_candidate(request->text, false);
    };
    std::size_t result = 0;
    for(auto const& peer : peers_) {
      if(!peer) continue;
      if(peer->deferred && std::holds_alternative<Malformed>(*peer->deferred)) continue;
      if(peer->deferred && ordinary(*peer->deferred)) ++result;
      for(auto& bytes : peer->ingress.buffered_frames()) {
        auto parsed = parse_human_frame(std::move(bytes));
        if(std::holds_alternative<Malformed>(parsed)) break;
        if(ordinary(parsed)) ++result;
      }
    }
    return result;
  }
  LocalDeliveryAdmission deliver_immediate(HumanReplyRoute route, std::string id, std::vector<Json> frames) {
    if(immediate_route_ && route == *immediate_route_ && id == immediate_id_) {
      immediate_route_.reset();
      immediate_id_.clear();
    } else if(side_route_ && route == *side_route_ && id == side_id_) {
      side_route_.reset();
      side_id_.clear();
    } else return {LocalDeliveryCode::wrong_route, route};
    for(std::size_t index = 0; index < max_peers; ++index) {
      auto& peer = peers_[index];
      if(!peer || peer->scope != route.scope) continue;
      auto admitted = enqueue(*peer, route, std::move(id), std::move(frames));
      if(!admitted.accepted()) {
        if(peer->outbox.pending()) peer->retire_after_output = true;
        else retire(index);
      }
      return admitted;
    }
    return {LocalDeliveryCode::wrong_route, route};
  }
  bool ready() const noexcept {
    if(phase_.state() != S::Reading && phase_.state() != S::Paused) return true;
    if(retired_ready() || (phase_.state() == S::Paused && vacant())) return true;
    return std::ranges::any_of(peers_, [](auto const& peer) {
      return peer && (peer->outbox.receipt_ready() || (peer->outbox.available() && (peer->deferred || peer->ingress.frame_ready())));
    });
  }
  [[nodiscard]] bool reserved() const noexcept { return outstanding_ || immediate_route_ || side_route_; }
  SocketInput take() {
    reap();
    if(auto receipt = take_delivery()) return std::move(*receipt);
    if(phase_.state() != S::Reading && phase_.state() != S::Paused) return LocalSocketError::listener_failed;
    if(outstanding_ || immediate_route_ || side_route_) return LocalSocketError::listener_failed;
    accept_ready();
    if(phase_.state() == S::Failed) return LocalSocketError::listener_failed;
    bool again = false;
    for(std::size_t i = 0; i < max_peers; ++i) {
      auto index = (cursor_ + i) % max_peers;
      auto& peer = peers_[index];
      if(!peer || !peer->outbox.available()) continue;
      // Bound administrative frames per peer per scan.
      for(unsigned budget = 0; budget < 16; ++budget) {
        std::optional<Parsed> next = std::exchange(peer->deferred, {});
        peer->deferred_control.reset();
        if(!next) {
          auto frame = peer->ingress.take_frame();
          if(std::holds_alternative<InputPending>(frame)) break;
          if(auto* end = std::get_if<InputEnd>(&frame)) {
            if(*end == InputEnd::invalid) std::fputs("native socket malformed frame\n", stderr);
            retire(index);
            break;
          }
          if(budget == 15) again = true;
          next.emplace(parse(std::get<std::string>(std::move(frame))));
        }
        auto parsed = std::move(*next);
        if(std::holds_alternative<SessionReady>(parsed)) continue;
        if(std::holds_alternative<Malformed>(parsed)) {
          std::fputs("native socket malformed request\n", stderr);
          retire(index);
          break;
        }
        if(auto* refused = std::get_if<Refusal>(&parsed)) {
          if(++request_ == 0) {
            fail();
            return LocalSocketError::listener_failed;
          }
          HumanReplyRoute route{peer->scope, request_};
          std::vector<Json> frames;
          if(profile_ == SocketProfile::configuration)
            frames.push_back({{"type", "response"}, {"ok", false}, {"error", {{"kind", "sidecar"}, {"message", std::move(refused->message)}}}});
          else frames.push_back({{"type", "error"}, {"error_text", "unsupported local human request"}, {"finish_reason", "error"}});
          auto admitted = enqueue(*peer, route, std::move(refused->id), std::move(frames));
          if(!admitted.accepted()) retire(index);
          // A parser-level refusal still consumes one exact physical
          // outbox credit. Publish its admission just like a domain reply.
          return admitted;
        }
        if(auto* configuration = std::get_if<ConfigurationRequest>(&parsed)) {
          if(++request_ == 0) {
            fail();
            return LocalSocketError::listener_failed;
          }
          HumanReplyRoute route{peer->scope, request_};
          outstanding_ = route;
          external_id_ = configuration->id;
          cursor_ = (index + 1) % max_peers;
          return LocalConfigurationMessage{route, std::move(configuration->id), configuration->query, std::move(configuration->cache)};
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
    if(auto receipt = take_delivery()) return std::move(*receipt);
    if(phase_.state() == S::Failed) return LocalSocketError::listener_failed;
    if(phase_.state() == S::Paused && vacant()) again = true;
    return again || ready() ? LocalSocketError::again : LocalSocketError::pending;
  }
  LocalDeliveryAdmission deliver(HumanReplyRoute route, std::string id, std::vector<Json> frames) {
    if(!outstanding_ || route != *outstanding_ || id != external_id_) return {LocalDeliveryCode::wrong_route, route};
    outstanding_.reset();
    external_id_.clear();
    for(std::size_t index = 0; index < max_peers; ++index) {
      auto& peer = peers_[index];
      if(!peer || peer->scope != route.scope) continue;
      auto admitted = enqueue(*peer, route, std::move(id), std::move(frames));
      if(!admitted.accepted()) {
        // A previously accepted preview still owns its exact receipt.
        // Retire after that output settles rather than dropping it.
        if(peer->outbox.pending()) peer->retire_after_output = true;
        else retire(index);
      }
      return admitted;
    }
    return {LocalDeliveryCode::wrong_route, route};
  }
  void close_wakeup(std::function<void()> wake) { close_wake_ = std::move(wake); }
  [[nodiscard]] bool close_started() const noexcept { return phase_.state() == S::Closing || phase_.state() == S::Closed; }
  void begin_close() noexcept {
    if(phase_.state() == S::Closed || phase_.state() == S::Closing) return;
    move<E::Close>();
    if(initialized_) {
      if(uv_poll_stop(&poll_)) cleanup_ok_ = false;
      uv_close(reinterpret_cast<uv_handle_t*>(&poll_), [](uv_handle_t* handle) {
        auto* self = static_cast<LocalFramedSocket*>(handle->data);
        self->joined_ = true;
        self->notify_close();
      });
    }
    for(std::size_t index = 0; index < peers_.size(); ++index) retire(index);
  }
  [[nodiscard]] bool close_ready() const noexcept {
    return phase_.state() == S::Closed || (phase_.state() == S::Closing && (!initialized_ || joined_) &&
                                           std::ranges::all_of(retiring_, [](auto const& peer) { return !peer || peer->close_ready(); }));
  }
  [[nodiscard]] std::optional<bool> finish_close() noexcept {
    if(phase_.state() == S::Closed) return close_ok_;
    if(phase_.state() != S::Closing) return {};
    reap();
    if(!close_ready()) return {};
    close_ok_ = !outstanding_ && !immediate_route_ && !side_route_ && cleanup_ok_;
    if(fd_ >= 0) {
      if(::close(fd_)) close_ok_ = false;
      fd_ = -1;
    }
    if(path_owned_) {
      struct stat current{};
      if(::lstat(path_.c_str(), &current)) {
        if(errno != ENOENT) close_ok_ = false;
      } else if(current.st_dev != bound_.st_dev || current.st_ino != bound_.st_ino || !S_ISSOCK(current.st_mode)) close_ok_ = false;
      else if(::unlink(path_.c_str())) close_ok_ = false;
      path_owned_ = false;
    }
    move<E::Joined>();
    close_wake_ = {};
    return close_ok_;
  }
  bool close() noexcept {
    begin_close();
    for(;;) {
      if(auto receipt = finish_close()) return *receipt;
      if(!uv_run(loop_, UV_RUN_ONCE) && !close_ready()) std::terminate();
    }
  }
};
// Logical endpoint membership and transport readiness are distinct.
// The same HubDirectory used by the resident's channel contract owns the
// actual local-human listener generation. The framed transport owns only
// OS handles, peer ingress, and physical delivery receipts.
class LocalHumanSocket::Impl {
  friend class LocalHumanSocket;
  using A = channel::HubAction;
  using C = channel::HubCode;
  using S = channel::HubState;
  using Directory = channel::HubDirectoryAccess;
  struct Slot {
    std::optional<channel::HubPin> pin;
    std::optional<LocalHubFailure> failure;
    std::optional<LocalHubCloseReceipt> closed;
    LocalFramedSocket transport;

    Slot(uv_loop_t* loop, std::size_t index) : transport(loop, SocketProfile::human, index) {}
    [[nodiscard]] channel::HubReceipt lifecycle(Directory const& directory) const noexcept {
      if(!pin) return {};
      return directory.borrow_ro()->observe(pin->endpoint, pin->mount);
    }
    [[nodiscard]] bool admitted(Directory const& directory) const noexcept {
      if(failure || !pin || closed) return false;
      auto facts = lifecycle(directory);
      return facts.code == C::ok && !facts.ticket && facts.value.state == S::Attached && facts.value.transport && facts.value.published;
    }
    std::optional<LocalHubFailure> step(Directory& directory, LocalHubStage stage, A action) {
      if(!pin) return LocalHubFailure{stage, C::stale};
      const auto drained = !transport.output_pending();
      auto candidate = directory->prepare({*pin, {action, drained}});
      if(candidate.code != C::ok) return LocalHubFailure{stage, candidate.code};
      if(!candidate.row || !candidate.row->lifecycle.ticket) return LocalHubFailure{stage, C::unavailable};
      auto ticket = candidate.row->lifecycle.ticket;
      auto committed = directory->commit({*pin, {ticket, drained}});
      if(committed.code != C::ok) {
        auto reverted = directory->abort({*pin, {ticket, drained}});
        return LocalHubFailure{stage, committed.code, reverted.code};
      }
      if(!committed.row || committed.row->lifecycle.ticket) return LocalHubFailure{stage, C::unavailable};
      return {};
    }
    [[nodiscard]] std::optional<LocalHubFailure> start(Directory& directory, std::string root, std::optional<channel::LocalSocketDeclaration> configured) {
      auto binding = configured ? std::optional<std::string>(configured->binding) : std::nullopt;
      auto claimed = configured ? directory->ensure({std::move(configured->endpoint), "socket", "socket", std::move(configured->binding)})
                                : directory->ensure({"pal:local-human", "local-socket", "local", "pal.sock"});
      if(claimed.code != C::ok) return LocalHubFailure{LocalHubStage::discover, claimed.code};
      if(!claimed.created || !claimed.row || !claimed.row->pin.mount) return LocalHubFailure{LocalHubStage::discover, C::unavailable};
      pin = std::move(claimed.row->pin);
      if(auto fault = step(directory, LocalHubStage::transition, A::BeginTransition)) return fault;
      if(!transport.start(std::move(root), std::move(binding))) {
        auto failed = step(directory, LocalHubStage::transport_setup, A::TransitionFailed);
        return LocalHubFailure{LocalHubStage::transport_setup, {}, failed ? failed->hub : std::nullopt};
      }
      if(auto fault = step(directory, LocalHubStage::register_transport, A::RegisterTransport)) return fault;
      if(auto fault = step(directory, LocalHubStage::publish, A::RequestPublish)) return fault;
      if(auto fault = step(directory, LocalHubStage::publish, A::BeginDrain)) return fault;
      if(auto fault = step(directory, LocalHubStage::publish, A::DrainComplete)) return fault;
      if(!admitted(directory)) return LocalHubFailure{LocalHubStage::publish, C::unavailable};
      return {};
    }
    void retain_failure(LocalHubFailure value) {
      if(!failure) failure = std::move(value);
    }
    void begin_cleanup(Directory& directory) {
      if(closed || transport.close_started()) return;
      auto observed = lifecycle(directory);
      if(observed.code != C::ok || observed.ticket) retain_failure({LocalHubStage::withdraw, observed.code == C::ok ? C::busy : observed.code});
      if(!failure && pin && (observed.value.published || observed.value.intent))
        if(auto fault = step(directory, LocalHubStage::withdraw, A::Withdraw)) retain_failure(std::move(*fault));
      if(!failure && pin && observed.value.transport)
        if(auto fault = step(directory, LocalHubStage::withdraw, A::BeginTransition)) retain_failure(std::move(*fault));
      // Always join the physical listener, including after an unresolved
      // hub-state refusal. Its exact logical debt is not erased.
      transport.begin_close();
    }
    [[nodiscard]] LocalHubCloseReceipt poll_cleanup(Directory& directory) {
      if(closed) return *closed;
      if(!transport.close_started()) return {true, LocalHubFailure{LocalHubStage::withdraw, C::stale}};
      auto joined = transport.finish_close();
      if(!joined) return {};
      if(!*joined) {
        auto fault = LocalHubFailure{LocalHubStage::transport_cleanup};
        if(!failure && pin && lifecycle(directory).value.state == S::Transitioning)
          if(auto transition = step(directory, LocalHubStage::transport_cleanup, A::TransitionFailed)) fault.compensation = transition->hub;
        retain_failure(std::move(fault));
      }
      if(!failure && pin) {
        if(lifecycle(directory).value.transport)
          if(auto fault = step(directory, LocalHubStage::retire, A::TransportRemoved)) retain_failure(std::move(*fault));
        if(!failure)
          if(auto fault = step(directory, LocalHubStage::retire, A::BeginRemove)) retain_failure(std::move(*fault));
        if(!failure)
          if(auto fault = step(directory, LocalHubStage::retire, A::RemoveComplete)) retain_failure(std::move(*fault));
        if(!failure) {
          auto erased = directory->erase(*pin);
          if(erased.code != C::ok) retain_failure({LocalHubStage::retire, erased.code});
          else pin.reset();
        }
      }
      closed.emplace(LocalHubCloseReceipt{true, failure});
      return *closed;
    }
  };
  const std::thread::id owner_ = std::this_thread::get_id();
  uv_loop_t* loop_;
  // One unique root-loan/HubDirectory writer. Slot operations use local
  // synchronous borrows; no slot owns or shares that directory.
  std::optional<channel::HubDirectory> standalone_directory_;
  Directory directory_;
  std::vector<std::unique_ptr<Slot>> slots_;
  std::function<void()> close_wake_;
  std::size_t cursor_ = 0, delivery_cursor_ = 0;
  bool on_owner() const noexcept { return owner_ == std::this_thread::get_id(); }
  [[nodiscard]] bool admitted() const noexcept {
    return on_owner() && !slots_.empty() && std::ranges::all_of(slots_, [&](auto const& slot) { return slot->admitted(directory_); });
  }
  [[nodiscard]] Slot* select(HumanReplyRoute route) const noexcept {
    auto index = route.scope >> local_scope_bits;
    if(!on_owner() || index >= slots_.size() || (route.scope & local_scope_mask) == 0) return nullptr;
    auto* slot = slots_[index].get();
    return slot->admitted(directory_) ? slot : nullptr;
  }
  [[nodiscard]] bool reserved() const noexcept {
    return std::ranges::any_of(slots_, [](auto const& slot) { return slot->transport.reserved(); });
  }
  [[nodiscard]] std::optional<LocalHubFailure> add(std::string root, std::optional<channel::LocalSocketDeclaration> declaration) {
    auto slot = std::make_unique<Slot>(loop_, slots_.size());
    slot->transport.close_wakeup(close_wake_);
    auto* current = slot.get();
    slots_.push_back(std::move(slot));
    return current->start(directory_, std::move(root), std::move(declaration));
  }

public:
  explicit Impl(uv_loop_t* loop) : loop_(loop), standalone_directory_(std::in_place), directory_(lease::access::make_rw(*standalone_directory_)) {}
  Impl(uv_loop_t* loop, Directory access) : loop_(loop), directory_(std::move(access)) {}
  ~Impl() {
    if(auto fault = close()) std::fprintf(stderr, "native local channel cleanup refused at stage %u\n", static_cast<unsigned>(fault->stage));
  }
  [[nodiscard]] std::optional<LocalHubFailure> start(std::string root, std::optional<channel::LocalSocketDeclaration> configured) {
    if(configured) return start_group(std::move(root), {std::move(*configured)});
    if(!on_owner()) return LocalHubFailure{LocalHubStage::discover, C::foreign_owner};
    if(!slots_.empty()) return LocalHubFailure{LocalHubStage::discover, C::busy};
    return add(std::move(root), {});
  }
  [[nodiscard]] std::optional<LocalHubFailure> start_group(std::string root, channel::LocalSocketPlan declarations) {
    if(!on_owner()) return LocalHubFailure{LocalHubStage::discover, C::foreign_owner};
    if(!slots_.empty()) return LocalHubFailure{LocalHubStage::discover, C::busy};
    if(declarations.empty() || declarations.size() > channel::max_local_endpoints) return LocalHubFailure{LocalHubStage::discover, C::invalid_snapshot};
    std::set<std::string> identities, bindings;
    for(auto const& value : declarations)
      if(value.root != root || !channel::local_binding(root, value.binding) || value.endpoint.empty() || !identities.insert(value.endpoint).second ||
         !bindings.insert(value.binding).second)
        return LocalHubFailure{LocalHubStage::discover, C::invalid_snapshot};
    slots_.reserve(declarations.size());
    for(auto& value : declarations)
      if(auto failure = add(root, std::move(value))) return failure;
    return {};
  }
  [[nodiscard]] channel::HubReceipt lifecycle() const noexcept {
    if(!on_owner()) return {C::foreign_owner};
    return slots_.empty() ? channel::HubReceipt{} : slots_.front()->lifecycle(directory_);
  }
  [[nodiscard]] bool ready() const noexcept {
    return !admitted() || std::ranges::any_of(slots_, [](auto const& slot) { return slot->transport.ready(); });
  }
  [[nodiscard]] LocalSocketInput take() {
    if(!admitted() || reserved()) return LocalSocketError::listener_failed;
    bool again = false;
    for(std::size_t n = 0; n < slots_.size(); ++n) {
      auto index = (cursor_ + n) % slots_.size();
      auto& slot = *slots_[index];
      if(!slot.transport.ready()) continue;
      auto value = slot.transport.take();
      if(auto* error = std::get_if<LocalSocketError>(&value)) {
        if(*error == LocalSocketError::pending) continue;
        if(*error == LocalSocketError::again) {
          again = true;
          continue;
        }
        return *error;
      }
      cursor_ = (index + 1) % slots_.size();
      return std::visit(
          [](auto item) -> LocalSocketInput {
            if constexpr(std::is_same_v<decltype(item), LocalConfigurationMessage>) return LocalSocketError::listener_failed;
            else return item;
          },
          std::move(value));
    }
    return again || ready() ? LocalSocketError::again : LocalSocketError::pending;
  }
  [[nodiscard]] std::optional<LocalImmediateRequest> take_immediate(bool interrupt_allowed, bool side_allowed, HumanImmediateResolver const& resolver) {
    if(!admitted() || !reserved()) return {};
    for(std::size_t n = 0; n < slots_.size(); ++n) {
      auto index = (cursor_ + n) % slots_.size();
      if(auto request = slots_[index]->transport.take_immediate(interrupt_allowed, side_allowed, resolver, true)) {
        cursor_ = (index + 1) % slots_.size();
        return request;
      }
    }
    return {};
  }
  [[nodiscard]] std::optional<LocalDeliveryReceipt> take_delivery() {
    if(!on_owner()) return {};
    for(std::size_t n = 0; n < slots_.size(); ++n) {
      auto index = (delivery_cursor_ + n) % slots_.size();
      if(auto receipt = slots_[index]->transport.take_delivery()) {
        delivery_cursor_ = (index + 1) % slots_.size();
        return receipt;
      }
    }
    return {};
  }
  [[nodiscard]] LocalHubCloseReceipt begin_cleanup() {
    if(!on_owner()) return {true, LocalHubFailure{LocalHubStage::withdraw, C::foreign_owner}};
    for(auto& slot : slots_) slot->begin_cleanup(directory_);
    return poll_cleanup();
  }
  [[nodiscard]] LocalHubCloseReceipt poll_cleanup() {
    if(!on_owner()) return {true, LocalHubFailure{LocalHubStage::withdraw, C::foreign_owner}};
    LocalHubCloseReceipt result{true, {}};
    for(auto& slot : slots_) {
      auto receipt = slot->poll_cleanup(directory_);
      if(!receipt.ready) result.ready = false;
      if(receipt.failure && !result.failure) result.failure = std::move(receipt.failure);
    }
    return result;
  }
  [[nodiscard]] std::optional<LocalHubFailure> close() noexcept {
    auto begun = begin_cleanup();
    if(begun.ready) return begun.failure;
    // Standalone only. The common Resident joins through the close wake
    // and never starts a nested libuv loop.
    for(auto& slot : slots_)
      if(!slot->closed) (void)slot->transport.close();
    return poll_cleanup().failure;
  }
};
LocalHumanSocket::LocalHumanSocket(uv_loop_t* loop) : impl_(std::make_unique<Impl>(loop)) {}
LocalHumanSocket::LocalHumanSocket(uv_loop_t* loop, channel::HubDirectoryAccess access) : impl_(std::make_unique<Impl>(loop, std::move(access))) {}
LocalHumanSocket::~LocalHumanSocket() = default;
std::optional<LocalHubFailure> LocalHumanSocket::start(std::string root, std::optional<channel::LocalSocketDeclaration> configured) {
  return impl_->start(std::move(root), std::move(configured));
}
std::optional<LocalHubFailure> LocalHumanSocket::start_group(std::string root, channel::LocalSocketPlan declarations) {
  return impl_->start_group(std::move(root), std::move(declarations));
}
std::optional<std::string> LocalHumanSocket::endpoint(HumanReplyRoute route) const {
  auto* slot = impl_->select(route);
  if(!slot || !slot->pin) return {};
  return slot->pin->endpoint;
}
channel::HubReceipt LocalHumanSocket::lifecycle() const noexcept { return impl_->lifecycle(); }
bool LocalHumanSocket::ready() const noexcept { return impl_->ready(); }
LocalSocketInput LocalHumanSocket::take() { return impl_->take(); }
std::size_t LocalHumanSocket::buffered_messages() const {
  if(!impl_->on_owner()) return 0;
  std::size_t result = 0;
  for(auto const& slot : impl_->slots_)
    if(slot->admitted(impl_->directory_)) result += slot->transport.buffered_messages();
  return result;
}
std::optional<LocalImmediateRequest> LocalHumanSocket::take_immediate(bool interrupt_allowed, bool side_allowed, HumanImmediateResolver const& resolver) {
  return impl_->take_immediate(interrupt_allowed, side_allowed, resolver);
}
LocalDeliveryAdmission LocalHumanSocket::deliver_immediate(HumanReplyRoute route, std::string id, std::vector<Json> frames) {
  auto* slot = impl_->select(route);
  if(!slot) return {LocalDeliveryCode::wrong_route, route};
  return slot->transport.deliver_immediate(route, std::move(id), std::move(frames));
}
LocalDeliveryAdmission LocalHumanSocket::present_delta(HumanReplyRoute route, std::string text) {
  auto* slot = impl_->select(route);
  if(!slot) return {LocalDeliveryCode::wrong_route, route, 0, LocalDeliveryKind::preview};
  return slot->transport.present_delta(route, std::move(text));
}
LocalDeliveryAdmission LocalHumanSocket::deliver(HumanReplyRoute route, std::string id, std::vector<Json> frames) {
  auto* slot = impl_->select(route);
  if(!slot) return {LocalDeliveryCode::wrong_route, route};
  return slot->transport.deliver(route, std::move(id), std::move(frames));
}
std::optional<LocalDeliveryReceipt> LocalHumanSocket::take_delivery() { return impl_->take_delivery(); }
bool LocalHumanSocket::output_pending() const noexcept {
  return impl_->on_owner() && std::ranges::any_of(impl_->slots_, [](auto const& slot) { return slot->transport.output_pending(); });
}
bool LocalHumanSocket::close_wakeup(std::function<void()> wake) noexcept {
  if(!impl_->on_owner()) return false;
  impl_->close_wake_ = std::move(wake);
  for(auto& slot : impl_->slots_) slot->transport.close_wakeup(impl_->close_wake_);
  return true;
}
LocalHubCloseReceipt LocalHumanSocket::begin_close() noexcept { return impl_->begin_cleanup(); }
LocalHubCloseReceipt LocalHumanSocket::poll_close() noexcept { return impl_->poll_cleanup(); }
std::optional<LocalHubFailure> LocalHumanSocket::close() noexcept { return impl_->close(); }
LocalConfigurationSocket::LocalConfigurationSocket(uv_loop_t* loop) : impl_(std::make_unique<LocalFramedSocket>(loop, SocketProfile::configuration)) {}
LocalConfigurationSocket::~LocalConfigurationSocket() = default;
bool LocalConfigurationSocket::start(std::string root) { return impl_->start(std::move(root)); }
bool LocalConfigurationSocket::ready() const noexcept { return impl_->ready(); }
LocalConfigurationInput LocalConfigurationSocket::take() {
  return std::visit(
      [](auto value) -> LocalConfigurationInput {
        if constexpr(std::is_same_v<decltype(value), LocalSocketMessage>) return LocalSocketError::listener_failed;
        else return value;
      },
      impl_->take());
}
LocalDeliveryAdmission LocalConfigurationSocket::deliver(HumanReplyRoute route, std::string id, ir::Json response) {
  return impl_->deliver(route, std::move(id), {std::move(response)});
}
std::optional<LocalDeliveryReceipt> LocalConfigurationSocket::take_delivery() { return impl_->take_delivery(); }
bool LocalConfigurationSocket::output_pending() const noexcept { return impl_->output_pending(); }
void LocalConfigurationSocket::close_wakeup(std::function<void()> wake) { impl_->close_wakeup(std::move(wake)); }
void LocalConfigurationSocket::begin_close() noexcept { impl_->begin_close(); }
std::optional<bool> LocalConfigurationSocket::poll_close() noexcept { return impl_->finish_close(); }
bool LocalConfigurationSocket::close() noexcept { return impl_->close(); }
}
