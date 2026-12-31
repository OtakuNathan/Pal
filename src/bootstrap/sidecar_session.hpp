#pragma once
#include <pal_native/interop/posix/open/flags.hpp>
#include <pal_native/bind_once.hpp>
#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "device_lifecycle.hpp"
#include "plugin_loop.hpp"
#include "plugin_transport.hpp"
#include "sidecar_launch.hpp"
#include <lease/lease.hpp>
#include <map>
#include <set>

namespace pal::native_v1::bootstrap::sidecar_host {
namespace transport = plugin_transport;
namespace service = config::plugin_service;
namespace launch = sidecar_launch;
using Json = nlohmann::ordered_json;
using Notify = Once<int>;

struct Declaration {
  std::string id;
  Json contract;
  plugin_child::Launch command;
  launch::Policy policy;
  launch::Grants grants;
  Id activation_timeout = 15000;
  Id shutdown_timeout = 4000;
  // Only the sealed, assignment-specific host roster has no static tools.
  // Its installed adapter compiles the pack once, before first publication.
  using Admission = bool (*)(Json const*);
  Admission scoped_manifest = nullptr;
  std::function<std::optional<std::string>()> setup{};
  std::map<std::string, std::string> on_request{};
};

// One slot per mounted plugin, irrespective of the number of facets. Only the
// Hub loop uses this object. The owner retains it through the last exit watcher.
// PluginServicePhase is the sole process transition authority. A live process
// generation and the non-reusable public attachment have different scopes.
class Session final {
  using S = service::S;
  using Action = service::Action;
  Loop owner_;
  Declaration spec_;
  std::function<void()> revoke_;
  transport::Demand demand_;
  using Views = std::vector<std::pair<Id, Json>>;
  std::function<Views()> published_;
  lifecycle::Device service_;
  using Event = lifecycle::Device::Event;
  using State = lifecycle::State;
  void transition(Event event) noexcept {
    if(!service_.apply(event)) trace("invalid service transition", UV_EINVAL);
  }
  State failed_at_ = State::Present;
  void fail_service() noexcept {
    if(service_.state() == State::Failed) return;
    failed_at_ = service_.state();
    transition(Event::Fault);
    stdio::line(stderr, {"plugin ", spec_.id.c_str(), " fault phase=", failure_stage()});
  }
  plugin_child::Child child_;
  transport::Channel channel_;
  transport::Socket transfer_;
  Id attachment_{}, touched_{}, kill_by_{};
  std::vector<Notify> opening_, closing_;
  // A fresh demand may arrive after idle eviction has started draining. It
  // never uses the retiring channel. Explicit retirement revokes the queue.
  std::optional<std::vector<Notify>> after_eviction_;
  int cleanup_error_{};
  // Preserve the cause when shutdown joins an already disconnected device.
  // A failed Drain on an initially healthy attachment still fails cleanup.
  int disconnected_before_retire_{};
  bool forced_{};
  std::size_t holds_{};
  // Deadline sweeps run independently of the invocation queue. A management
  // probe can join a short sweep, but it may never wait out an actual tool.
  std::size_t sweeps_{};
  Id sweep_serial_{}, probe_until_{};
  std::optional<Notify> after_sweep_;
  std::set<std::string> deliveries_;
  // Loop-local command surface. Peers retain a read lease on this
  // endpoint, never the Session or the process and channel it owns.
  class Contact final {
    friend Session;
    Session* const slot_;

  public:
    explicit Contact(Session* owner) noexcept : slot_(owner) {}
    Contact(Contact const&) = delete;
    std::string identity() const { return slot_->identity(); }
    Id attachment() const noexcept { return slot_->attachment(); }
    std::size_t pending_requests() const noexcept { return slot_->pending_requests(); }
    bool active() const noexcept { return slot_->active(); }
    void registered() const noexcept { slot_->registered(); }
    bool in_use() const noexcept { return slot_->holds_ || !slot_->deliveries_.empty(); }
    void protocol_error(Id attachment) const noexcept {
      if(slot_->attachment() != attachment || !active()) return;
      slot_->trace("invalid event response", UV_EPROTO);
      slot_->channel_.protocol_error();
    }
    bool unavailable() const noexcept { return slot_->unavailable(); }
    void activate(Notify done) const noexcept { slot_->activate(transfer::move(done)); }
    void retire(Notify done) const noexcept { slot_->retire(transfer::move(done)); }
    void begin_sweep() const noexcept { slot_->begin_sweep(); }
    void end_sweep() const noexcept { slot_->end_sweep(); }
    bool transfer(int fd, Id link) const noexcept { return slot_->transfer(fd, link); }
    void hold() const noexcept { slot_->hold(); }
    void release() const noexcept { slot_->release(); }
    bool reserve(std::string token) const { return slot_->reserve(transfer::move(token)); }
    bool reserved(std::string token) const { return slot_->reserved(transfer::move(token)); }
    void settle(std::string token) const { slot_->settle(transfer::move(token)); }
    template <class M> Id request(std::string body, transport::Deadline deadline, transport::ResponsePort done) const noexcept {
      return slot_->request<M>(transfer::move(body), deadline, transfer::move(done));
    }
  } contact_{this};
  lease::access::shared_access<Contact const> access_ = lease::access::make_ro(std::as_const(contact_));
  void trace(char const* stage, int error) const noexcept {
    stdio::line(stderr, {"plugin ", spec_.id.c_str(), " attachment ", std::to_string(attachment_), " ", stage, " (", std::to_string(error), ")"});
  }
  static void complete(std::vector<Notify> pending, int code) noexcept {
    for(auto cb = pending.begin(); cb != pending.end(); ++cb) (*cb)(code);
  }
  void wake(int rc) noexcept { complete(std::exchange(opening_, {}), rc); }
  void joined(int rc) noexcept {
    kill_by_ = 0;
    auto error = std::exchange(cleanup_error_, 0);
    if(error || rc) trace("attachment cleanup failed", error ? error : rc);
    auto waiting = std::exchange(after_eviction_, std::nullopt);
    complete(std::exchange(closing_, {}), error ? error : rc);
    if(!waiting || waiting->empty()) return;
    if(error || rc || !dormant()) return complete(*transfer::move(waiting), error ? error : rc ? rc : UV_ECANCELED);
    lease::access::make_rw(opening_).assign(*transfer::move(waiting));
    spawn(child_.launch());
  }
  void exited(plugin_child::Exit exit) noexcept {
    if(exit.generation != child_.generation()) return trace("stale exit", UV_EINVAL);
    auto step = child_.exited(exit.generation, owner_->now());
    auto forced = std::exchange(forced_, false);
    auto disconnected = std::exchange(disconnected_before_retire_, 0);
    auto code = (exit.status || exit.signal) && !(forced && exit.signal == SIGKILL) ? UV_EIO : 0;
    if(step.action != Action::detached) trace("unexpected exit", exit.signal ? -exit.signal : static_cast<int>(exit.status));
    auto failed = std::exchange(opening_, {});
    auto settling = std::exchange(deliveries_, {});
    if(revoke_) revoke_();
    transfer_.reset();
    channel_.close();
    if(!settling.empty()) trace("unsettled deliveries", static_cast<int>(settling.size()));
    if(step.action == Action::delay || step.action == Action::unavailable) {
      // Dock offers an optional retry. A failed installed attachment requires
      // an explicit repair, even when its admission policy is on demand.
      fail_service();
      if(child_.stop(exit.generation).action != Action::detached) trace("fault cleanup refused", UV_EINVAL);
      stdio::line(stderr, {"plugin ", spec_.id.c_str(), " faulted; inspect and attach or reload explicitly"});
      joined(0);
    } else if(step.action == Action::detached) {
      if(service_.state() == State::Stopping) transition(Event::Stop);
      if(unavailable() && settling.empty()) code = 0;
      if(disconnected) {
        trace("reaped disconnected attachment", disconnected);
        if(code) trace("disconnected child exit", exit.signal ? -exit.signal : static_cast<int>(exit.status));
        // The process is reaped. Its original transport failure belongs to
        // the attachment. Outstanding delivery obligations are still fatal.
        code = settling.empty() ? 0 : UV_EIO;
      }
      joined(code);
    } else trace("exit transition refused", static_cast<int>(step.code));
    complete(transfer::move(failed), UV_ECONNRESET);
  }
  void terminate() noexcept { terminate(false); }
  void terminate(bool cancelling_start) noexcept {
    if(!child_.pid()) return;
    auto rc = child_.terminate(child_.generation(), SIGKILL);
    if(!rc && cancelling_start) forced_ = true;
    if(rc && rc != UV_ESRCH) trace("termination failed", rc);
  }
  void broken(int rc) noexcept {
    trace("activation failed", rc);
    auto failed = std::exchange(opening_, {});
    fail_service();
    // The caller already owns the activation error. Reaping the same
    // failed child must not manufacture a second, cleanup error.
    if(child_.state() == S::Starting) {
      auto id = child_.generation();
      if(child_.stop(id).action != Action::terminate) trace("failed to retire launch", UV_EINVAL);
      // The failed handshake is already reported. Reaping our own startup cancellation is successful cleanup.
      if(child_.pid()) terminate(true);
      else exited({id, 0, 0});
    }
    complete(transfer::move(failed), rc);
  }
  void authenticated(Id id, transport::Response response) noexcept {
    if(id != attachment_ || child_.state() != S::Starting) return;
    auto* body = std::get_if<sidecar::Receipt>(&response);
    if(!body || !body->accepted) return broken(UV_EPROTO);
    auto live = Json::parse(body->body, nullptr, false);
    if(spec_.scoped_manifest && spec_.contract.is_null()) {
      if(!spec_.scoped_manifest(&live)) return broken(UV_EPROTO);
      wire_json::replace(&spec_.contract, transfer::move(live));
    } else if(live != spec_.contract) return broken(UV_EPROTO);
    transition(Event::Initialized);
    if(spec_.setup) {
      auto wire = spec_.setup();
      if(!wire) return broken(UV_EACCES);
      return (void)channel_.exchange<sidecar::Configure>(*transfer::move(wire), spec_.activation_timeout,
                                                         transport::ResponsePort{[self = access_, id](auto answer) {
                                                           if(id != self->slot_->attachment_ || self->slot_->child_.state() != S::Starting) return;
                                                           auto* ack = std::get_if<sidecar::Receipt>(&answer);
                                                           if(!ack || !ack->accepted || !ack->body.empty()) return self->slot_->broken(UV_EPROTO);
                                                           self->slot_->configured();
                                                         }});
    }
    if(spec_.contract.contains("post_events")) {
      auto msg = Json{{"op", "events"}};
      if(!spec_.on_request.empty()) {
        auto names = Json::array();
        for(auto it = spec_.on_request.cbegin(); it != spec_.on_request.cend(); ++it) names.push_back(it->first);
        wire_json::put(&msg, "authorized_services", transfer::move(names));
      }
      return (void)channel_.exchange<sidecar::Configure>(msg.dump(), spec_.activation_timeout, transport::ResponsePort{[self = access_, id](auto answer) {
                                                           if(id != self->slot_->attachment_ || self->slot_->child_.state() != S::Starting) return;
                                                           auto* ack = std::get_if<sidecar::Receipt>(&answer);
                                                           if(!ack || !ack->accepted) return self->slot_->broken(UV_EPROTO);
                                                           self->slot_->configured();
                                                         }});
    }
    configured();
  }
  void configured() noexcept {
    // Both crash recovery and ordinary idle eviction lose process-local
    // revision bindings. Re-establish them before releasing queued calls.
    if(published_) return restore(published_());
    available();
  }
  void restore(Views expected) noexcept {
    if(expected.empty()) return available();
    auto revision = expected.back().first;
    channel_.exchange<sidecar::Projection>(Json{{"revision", revision}}.dump(), spec_.activation_timeout,
                                           transport::ResponsePort{ff_static::bind_once(
                                               [self = access_, id = attachment_](auto expected, auto response) {
                                                 if(id != self->slot_->attachment_ || self->slot_->child_.state() != S::Starting) return;
                                                 auto* ack = std::get_if<sidecar::Receipt>(&response);
                                                 if(!ack || !ack->accepted || Json::parse(ack->body, nullptr, false) != expected.back().second)
                                                   return self->slot_->broken(UV_EPROTO);
                                                 expected.pop_back();
                                                 self->slot_->restore(std::exchange(expected, {}));
                                               },
                                               transfer::move(expected))});
  }
  void available() noexcept {
    touched_ = owner_->now();
    if(child_.authenticate(child_.generation(), touched_).action != Action::available) return broken(UV_EINVAL);
    transition(Event::Started);
    wake(0);
  }
  void handshake(Id id, transport::Response response) noexcept {
    if(id != attachment_ || child_.state() != S::Starting) return;
    auto* hello = std::get_if<sidecar::Receipt>(&response);
    if(!hello || !hello->accepted || hello->body != spec_.id) return broken(UV_EPROTO);
    transition(Event::Connected);
    channel_.exchange<sidecar::Describe>({}, spec_.activation_timeout,
                                         transport::ResponsePort{[self = access_, id](auto desc) { self->slot_->authenticated(id, transfer::move(desc)); }});
  }
  void spawn(service::Step step) noexcept {
    if(step.action != Action::spawn) return wake(UV_EINVAL);
    transition(Event::Connect);
    attachment_ = owner_->issue();
    if(!attachment_) return broken(UV_EOVERFLOW);
    auto opened = transport::open_pair();
    if(auto* rc = std::get_if<int>(&opened)) return broken(*rc);
    auto sockets = std::get<transport::Pair>(transfer::move(opened));
    auto rights = transport::open_pair(SOCK_DGRAM);
    if(auto* rc = std::get_if<int>(&rights)) return broken(*rc);
    auto delivery = std::get<transport::Pair>(transfer::move(rights));
    transfer_.reset(delivery.host.take());
    auto command = spec_.command;
    command.peer_fd = *delivery.child;
    command.private_fd = *sockets.child;
    auto plan = launch::local(transfer::move(command), spec_.policy, spec_.grants);
    if(!std::holds_alternative<plugin_child::Launch>(plan)) return broken(UV_EPERM);
    if(auto rc = owner_->submit(
           [this](uv_loop_t* loop, transport::Socket host) noexcept {
             return channel_.bind(loop, transfer::move(host), attachment_,
                                  (spec_.contract.contains("consumes") || spec_.contract.contains("post_events")) ? demand_ : transport::Demand{});
           },
           sockets.host.take()))
      return broken(rc);
    if(auto rc = owner_->submit(
           [this, step](uv_loop_t* loop, plugin_child::Launch spec) noexcept {
             return child_.spawn(loop, step, transfer::move(spec), [self = access_](auto exit) { self->slot_->exited(exit); });
           },
           std::get<plugin_child::Launch>(transfer::move(plan))))
      return broken(rc);
    sockets.child.reset();
    channel_.exchange<sidecar::Handshake>(spec_.id, spec_.activation_timeout, transport::ResponsePort{[self = access_, id = attachment_](auto hello) {
                                            self->slot_->handshake(id, transfer::move(hello));
                                          }});
  }
  void shutdown(transport::Response result) noexcept {
    if(child_.state() != S::Stopping) return;
    auto* drain = std::get_if<sidecar::Receipt>(&result);
    if(!drain || !drain->accepted) {
      cleanup_error_ = UV_EBUSY;
      return terminate();
    }
    channel_.exchange<sidecar::Shutdown>({}, 1500, transport::ResponsePort{[self = access_](transport::Response reply) {
                                           auto* ack = std::get_if<sidecar::Receipt>(&reply);
                                           if(self->slot_->child_.state() != S::Stopping) return;
                                           if(!ack || !ack->accepted) {
                                             self->slot_->cleanup_error_ = UV_EIO;
                                             return self->slot_->terminate();
                                           }
                                           self->slot_->kill_by_ = self->slot_->owner_->now() + self->slot_->spec_.shutdown_timeout;
                                         }});
  }

public:
  Session(Loop owner, Declaration spec, std::function<void()> revoke)
      : owner_(transfer::move(owner)), spec_(transfer::move(spec)), revoke_(transfer::move(revoke)) {}
  Session(Loop owner, Declaration spec) : Session(transfer::move(owner), transfer::move(spec), {}) {}

  bool replace(Declaration spec) noexcept {
    if(!dormant() || !opening_.empty() || !closing_.empty() || holds_ || !deliveries_.empty() || spec.id != spec_.id) return false;
    if(service_.state() == State::Failed) transition(Event::Reset);
    lease::access::make_rw(spec_).assign(transfer::move(spec));
    return true;
  }
  void revoke_handler(std::function<void()> handler) { lease::access::make_rw(revoke_).assign(transfer::move(handler)); }
  void listener(transport::Demand listener) { lease::access::make_rw(demand_).assign(transfer::move(listener)); }
  std::string identity() const { return spec_.id; }
  std::string provider(std::string service) const {
    auto it = spec_.on_request.find(service);
    return it == spec_.on_request.end() ? std::string{} : it->second;
  }
  bool offers(std::string service) const {
    auto it = spec_.contract.find("provides");
    return it != spec_.contract.end() && std::ranges::find(*it, Json(service)) != it->end();
  }
  void published(std::function<Views()> views) { lease::access::make_rw(published_).assign(transfer::move(views)); }
  char const* failure_stage() const noexcept {
    switch(unavailable() ? failed_at_ : service_.state()) {
    case State::Connecting:
      return "handshake";
    case State::Initializing:
      return "init";
    case State::Starting:
      return "start";
    case State::Registering:
      return "registration";
    case State::Active:
      return "active";
    case State::Stopping:
      return "stop";
    default:
      return "attachment";
    }
  }
  bool unavailable() const noexcept { return service_.state() == State::Failed; }
  void registered() noexcept {
    if(service_.state() == State::Registering) transition(Event::Register);
  }
  void receipt(Id serial, bool accepted) noexcept {
    if(int status = channel_.event_receipt(serial, accepted)) {
      trace("event receipt unavailable", status);
      channel_.protocol_error();
    }
  }
  Session(Session const&) = delete;
  Session& operator=(Session const&) = delete;
  Id attachment() const noexcept { return attachment_; }
  std::size_t pending_requests() const noexcept { return channel_.pending(); }
  bool active() const noexcept { return child_.admits(child_.generation()) && channel_.connected(); }
  bool dormant() const noexcept { return child_.state() == S::Dormant; }
  bool resident() const noexcept { return spec_.policy.residency == launch::Residency::resident; }
  bool needs_preparation() const noexcept { return resident() || spec_.contract.contains("projection"); }
  auto port() const noexcept { return access_; }
  void activate(Notify done) noexcept {
    if(unavailable()) return done(UV_ENOTCONN);
    if(active()) {
      touched_ = owner_->now();
      return done(0);
    }
    if(child_.state() == S::Stopping && after_eviction_) {
      if(after_eviction_->size() >= 28) return done(UV_EBUSY);
      after_eviction_->push_back(transfer::move(done));
      return;
    }
    if(opening_.size() >= dock::ordinary_limit) return done(UV_EBUSY);
    if(child_.state() != S::Starting && !dormant()) return done(UV_ENOTCONN);
    opening_.push_back(transfer::move(done));
    if(dormant()) spawn(child_.launch());
  }
  Json admitted() const { return spec_.contract; }
  // Owner-only fault path. No cooperative Drain on a broken transport.
  void isolate() noexcept {
    if(dormant() || child_.state() == S::Stopping) return;
    fail_service();
    auto step = child_.stop(child_.generation());
    if(step.action == Action::detached) return joined(0);
    if(step.action != Action::terminate) return trace("isolation refused", UV_EINVAL);
    if(revoke_) revoke_();
    wake(UV_ECANCELED);
    forced_ = true;
    terminate();
  }
  void retire(Notify done, bool idle) noexcept {
    if(dormant()) return done(0);
    closing_.push_back(transfer::move(done));
    if(child_.state() == S::Stopping) {
      if(!idle && after_eviction_) {
        auto waiting = std::exchange(after_eviction_, std::nullopt);
        complete(*transfer::move(waiting), UV_ECANCELED);
      }
      return;
    }
    if(idle) after_eviction_.emplace();
    bool graceful = active();
    if(!unavailable()) transition(Event::Withdraw);
    bool starting = child_.state() == S::Starting;
    if(child_.state() == S::Ready && !graceful) disconnected_before_retire_ = channel_.disconnect_code();
    auto step = child_.stop(child_.generation());
    if(step.action == Action::detached) return joined(0);
    if(step.action != Action::terminate) return joined(UV_EINVAL);
    kill_by_ = owner_->now() + 4000;
    wake(UV_ECANCELED);
    // The Hub may shut down during an attachment handshake.
    // No device was published, so no cooperative drain can be requested.
    if(!graceful) return terminate(starting);
    channel_.exchange<sidecar::Drain>({}, 1500, transport::ResponsePort{[self = access_](auto reply) { self->slot_->shutdown(transfer::move(reply)); }});
  }
  void retire(Notify done) noexcept { return retire(transfer::move(done), false); }

  void begin_sweep() noexcept {
    ++sweeps_;
    ++sweep_serial_;
  }
  Notify take_probe() noexcept {
    auto pending = after_sweep_->take();
    after_sweep_.reset();
    return pending;
  }
  void end_sweep() noexcept {
    if(!sweeps_) return trace("unmatched deadline sweep", UV_EINVAL);
    if(!--sweeps_ && after_sweep_) {
      auto done = take_probe();
      if(!active() || owner_->now() >= probe_until_) return done(UV_EBUSY);
      probe(transfer::move(done), false, probe_until_);
    }
  }
  void probe(Notify done, bool eviction, Id until) noexcept {
    if(dormant() || child_.state() == S::Failed || child_.state() == S::Waiting) return done(0);
    if(!active() || holds_ || !deliveries_.empty()) return done(UV_EBUSY);
    if(!until) until = owner_->now() + 1200;
    if(!eviction && sweeps_ && !after_sweep_ && owner_->now() < until) {
      probe_until_ = until;
      after_sweep_.emplace(transfer::move(done));
      return;
    }
    if(channel_.pending() || sweeps_) return done(UV_EBUSY);
    auto prev = touched_;
    auto silence = eviction && spec_.contract.contains("provides") ? std::to_string(spec_.policy.idle_timeout_seconds) : std::string{};
    channel_.exchange<sidecar::ProbeIdle>(transfer::move(silence), 1500,
                                          transport::ResponsePort{ff_static::bind_once(
                                              [self = access_, prev, eviction, until, sweep = sweep_serial_](auto done, transport::Response response) {
                                                auto* reply = std::get_if<sidecar::Receipt>(&response);
                                                if(!reply || !reply->accepted || (reply->body != "true" && reply->body != "false")) return done(UV_EPROTO);
                                                if(!eviction && self->slot_->sweep_serial_ != sweep && self->slot_->active() &&
                                                   self->slot_->owner_->now() < until)
                                                  return self->slot_->probe(done.take(), false, until);
                                                done(reply->body == "true" && self->slot_->active() && !self->slot_->channel_.pending() &&
                                                             !self->slot_->holds_ && self->slot_->deliveries_.empty() && self->slot_->touched_ == prev
                                                         ? 0
                                                         : UV_EBUSY);
                                              },
                                              transfer::move(done))});
  }
  void probe(Notify done) noexcept { return probe(transfer::move(done), false, 0); }

  void tick(bool serving) noexcept {
    Id now = owner_->now();
    if(after_sweep_ && now >= probe_until_) take_probe()(UV_EBUSY);
    if(kill_by_ && now >= kill_by_) {
      kill_by_ = 0;
      cleanup_error_ = UV_ETIMEDOUT;
      trace("shutdown timeout", cleanup_error_);
      return terminate();
    }
    if(child_.state() == S::Ready && !channel_.connected()) {
      trace("connection lost", channel_.disconnect_code());
      auto rc = child_.disconnect(child_.generation());
      if(rc && rc != UV_ESRCH) trace("disconnected child reap failed", rc);
      return;
    }
    if(!active() || resident() || serving || sweeps_ || holds_ || channel_.pending() || !deliveries_.empty() ||
       now - touched_ < 1000ULL * spec_.policy.idle_timeout_seconds)
      return;
    touched_ = now;
    probe(Notify{[self = access_](int rc) {
            if(!rc)
              self->slot_->retire(Notify{[self](int status) {
                                    if(status) self->slot_->trace("idle retirement failed", status);
                                  }},
                                  true);
            else if(rc != UV_EBUSY) self->slot_->trace("idle probe failed", rc);
          }},
          true, 0);
  }
  void tick() noexcept { return tick(false); }

  bool transfer(int descriptor, Id link, bool staging) noexcept {
    if((!active() && !(staging && child_.state() == S::Starting)) || !transfer_ || descriptor < 0 || !link ||
       !dock::can_submit(channel_.pending(), dock::Credit::ordinary))
      return false;
    // The private datagram carries exactly one descriptor and one correlation
    // number. All capability facts travel on the authenticated Portal stream.
    auto label = std::to_string(link);
    iovec bytes{label.data(), label.size()};
    alignas(cmsghdr) unsigned char control[CMSG_SPACE(sizeof(int))]{};
    msghdr m{
        .msg_name = nullptr, .msg_namelen = 0, .msg_iov = &bytes, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof(control), .msg_flags = 0};
    // One SCM_RIGHTS item. CMSG_LEN(0) includes native header padding.
    static_assert(sizeof(cmsghdr) <= CMSG_LEN(0));
    static_assert(CMSG_LEN(0) + sizeof(int) <= sizeof(control));
    cmsghdr header{};
    header.cmsg_level = SOL_SOCKET;
    header.cmsg_type = SCM_RIGHTS;
    header.cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(control, &header, sizeof(header));
    std::memcpy(control + CMSG_LEN(0), &descriptor, sizeof(descriptor));
    ssize_t n;
    do {
#ifdef MSG_NOSIGNAL
      n = ::sendmsg(*transfer_, &m, MSG_NOSIGNAL);
#else
      n = ::sendmsg(*transfer_, &m, 0);
#endif
    } while(n < 0 && errno == EINTR);
    return n == static_cast<ssize_t>(label.size());
  }
  bool transfer(int descriptor, Id link) noexcept { return transfer(descriptor, transfer::move(link), false); }

  void hold() noexcept { ++holds_; }
  void release() noexcept {
    if(!holds_) return trace("unmatched release", UV_EINVAL);
    --holds_;
    touched_ = owner_->now();
  }
  bool reserve(std::string token) { return active() && deliveries_.insert(transfer::move(token)).second; }
  bool reserved(std::string token) { return deliveries_.contains(token); }
  void settle(std::string token) { deliveries_.erase(token); }
  template <class M> Id request(std::string body, transport::Deadline timeout, transport::ResponsePort done) noexcept {
    if(!active()) {
      done(transport::Trouble{UV_ENOTCONN, transport::wire::errc::transport_failed, false});
      return 0;
    }
    touched_ = owner_->now();
    return channel_.exchange<M>(transfer::move(body), timeout,
                                transport::ResponsePort{ff_static::bind_once(
                                    [self = access_](auto done, transport::Response response) {
                                      self->slot_->touched_ = self->slot_->owner_->now();
                                      done(transfer::move(response));
                                    },
                                    transfer::move(done))});
  }
};
using Endpoint = decltype(std::declval<Session const>().port());
}
