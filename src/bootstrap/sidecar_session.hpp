#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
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
    mutable Declaration spec_;
    std::function<void()> revoke_;
    transport::Demand demand_;
    using Views = std::vector<std::pair<Id, Json>>;
    std::function<Views()> published_;
    mutable Id recovering_{};
    mutable plugin_child::Child child_;
    mutable transport::Channel channel_;
    mutable transport::Socket transfer_;
    transport::Pair events_;
    mutable Id attachment_{}, touched_{}, kill_by_{};
    mutable std::vector<Notify> opening_, closing_;
    // A fresh demand may arrive after idle eviction has started draining. It
    // never uses the retiring channel. Explicit retirement revokes the queue.
    mutable std::optional<std::vector<Notify>> after_eviction_;
    mutable int cleanup_error_{};
    mutable std::size_t holds_{};
    // Deadline sweeps run independently of the invocation queue. A management
    // probe can join a short sweep, but it may never wait out an actual tool.
    mutable std::size_t sweeps_{};
    mutable Id sweep_serial_{}, probe_until_{};
    mutable std::optional<Notify> after_sweep_;
    mutable std::set<std::string> deliveries_;
    lease::access::shared_access<Session const> access_ =
        lease::access::make_ro(std::as_const(*this));
    void trace(char const* stage, int error) const noexcept {
        std::fprintf(stderr, "plugin %s attachment %llu %s (%d)\n", spec_.id.c_str(),
                     static_cast<unsigned long long>(attachment_), stage, error);
    }
    static void complete(std::vector<Notify> pending, int code) noexcept {
        for (auto cb = pending.begin(); cb != pending.end(); ++cb)
            (*cb)(code);
    }
    void wake(int rc) const noexcept {
        complete(std::exchange(opening_, {}), rc);
    }
    void joined(int rc) const noexcept {
        kill_by_ = 0;
        auto error = std::exchange(cleanup_error_, 0);
        if (error || rc)
            trace("attachment cleanup failed", error ? error : rc);
        auto waiting = std::exchange(after_eviction_, std::nullopt);
        complete(std::exchange(closing_, {}), error ? error : rc);
        if (!waiting || waiting->empty())
            return;
        if (error || rc || !dormant())
            return complete(*transfer::move(waiting), error ? error : rc ? rc : UV_ECANCELED);
        lease::access::make_rw(opening_).assign(*transfer::move(waiting));
        spawn(child_.launch());
    }
    void exited(plugin_child::Exit exit) const noexcept {
        if (exit.generation != child_.generation())
            return trace("stale exit", UV_EINVAL);
        auto step = child_.exited(exit.generation, owner_->now());
        auto code = (exit.status || exit.signal) ? UV_EIO : 0;
        if (step.action != Action::detached)
            trace("unexpected exit", exit.signal ? -exit.signal : static_cast<int>(exit.status));
        auto failed = std::exchange(opening_, {});
        auto settling = std::exchange(deliveries_, {});
        if (revoke_)
            revoke_();
        transfer_.reset();
        channel_.close();
        if (!settling.empty())
            trace("unsettled deliveries", static_cast<int>(settling.size()));
        if (step.action == Action::delay) {
            std::fprintf(stderr, "plugin %s attachment exited, retry delay %llu ms\n",
                         spec_.id.c_str(), static_cast<unsigned long long>(step.delay_ms));
            auto retry = [self = access_](Id id) {
                auto next = self->child_.retry(id, self->owner_->now());
                if (next.action == Action::spawn) {
                    self->recovering_ = next.generation;
                    self->spawn(next);
                } else
                    self->trace("retry refused", static_cast<int>(next.code));
            };
            auto rc = owner_->submit(
                [this, step](uv_loop_t* loop, plugin_child::Wake wake) noexcept {
                    return child_.delay(loop, step, transfer::move(wake));
                },
                plugin_child::Wake{transfer::move(retry)});
            if (rc) {
                trace("retry timer unavailable", rc);
                if (child_.timer_error(step.generation).action != Action::unavailable)
                    trace("retry retirement failed", UV_EINVAL);
            }
        } else if (step.action == Action::unavailable)
            trace("recovery exhausted", UV_ECONNABORTED);
        else if (step.action == Action::detached)
            joined(code);
        else
            trace("exit transition refused", static_cast<int>(step.code));
        complete(transfer::move(failed), UV_ECONNRESET);
    }
    void terminate() const noexcept {
        if (!child_.pid())
            return;
        auto rc = child_.terminate(child_.generation(), SIGKILL);
        if (rc && rc != UV_ESRCH)
            trace("termination failed", rc);
    }
    void broken(int rc) const noexcept {
        trace("activation failed", rc);
        auto failed = std::exchange(opening_, {});
        if (child_.state() == S::Starting) {
            auto id = child_.generation();
            if (child_.stop(id).action != Action::terminate)
                trace("failed to retire launch", UV_EINVAL);
            if (child_.pid())
                terminate();
            else
                exited({id, 0, 0});
        }
        complete(transfer::move(failed), rc);
    }
    void authenticated(Id id, transport::Response response) const noexcept {
        if (id != attachment_ || child_.state() != S::Starting)
            return;
        auto* body = std::get_if<sidecar::Receipt>(&response);
        if (!body || !body->accepted)
            return broken(UV_EPROTO);
        auto live = Json::parse(body->body, nullptr, false);
        if (spec_.scoped_manifest && spec_.contract.is_null()) {
            if (!spec_.scoped_manifest(&live))
                return broken(UV_EPROTO);
            wire_json::replace(&spec_.contract, transfer::move(live));
        } else if (live != spec_.contract)
            return broken(UV_EPROTO);
        if (spec_.setup) {
            auto wire = spec_.setup();
            if (!wire)
                return broken(UV_EACCES);
            return (void)channel_.exchange<sidecar::Configure>(
                *transfer::move(wire), spec_.activation_timeout,
                transport::ResponsePort{[self = access_, id](auto answer) {
                    if (id != self->attachment_ || self->child_.state() != S::Starting)
                        return;
                    auto* ack = std::get_if<sidecar::Receipt>(&answer);
                    if (!ack || !ack->accepted || !ack->body.empty())
                        return self->broken(UV_EPROTO);
                    self->available();
                }});
        }
        if (spec_.contract.contains("tool_observations") || spec_.contract.contains("tasks")) {
            if (!events_.child || !transfer(*events_.child, attachment_, true))
                return broken(UV_EPROTO);
            auto msg = Json{{"op", "events"}, {"link", attachment_}};
            if (!spec_.on_request.empty()) {
                auto names = Json::array();
                for (auto it = spec_.on_request.cbegin(); it != spec_.on_request.cend(); ++it)
                    names.push_back(it->first);
                wire_json::put(&msg, "authorized_services", transfer::move(names));
            }
            return (void)channel_.exchange<sidecar::Configure>(
                msg.dump(), spec_.activation_timeout,
                transport::ResponsePort{[self = access_, id](auto answer) {
                    if (id != self->attachment_ || self->child_.state() != S::Starting)
                        return;
                    auto* ack = std::get_if<sidecar::Receipt>(&answer);
                    if (!ack || !ack->accepted)
                        return self->broken(UV_EPROTO);
                    self->available();
                }});
        }
        if (recovering() && published_)
            return restore(published_());
        available();
    }
    void restore(Views expected) const noexcept {
        if (expected.empty())
            return available();
        auto revision = expected.back().first;
        channel_.exchange<sidecar::Projection>(
            Json{{"revision", revision}}.dump(), spec_.activation_timeout,
            transport::ResponsePort{[self = access_, id = attachment_,
                                     expected = transfer::move(expected)](auto response) mutable {
                if (id != self->attachment_ || self->child_.state() != S::Starting)
                    return;
                auto* ack = std::get_if<sidecar::Receipt>(&response);
                if (!ack || !ack->accepted ||
                    Json::parse(ack->body, nullptr, false) != expected.back().second)
                    return self->broken(UV_EPROTO);
                expected.pop_back();
                self->restore(std::exchange(expected, {}));
            }});
    }
    void available() const noexcept {
        touched_ = owner_->now();
        if (child_.authenticate(child_.generation(), touched_).action != Action::available)
            return broken(UV_EINVAL);
        if (recovering()) {
            std::fprintf(stderr, "plugin %s attachment restored\n", spec_.id.c_str());
            recovering_ = 0;
        }
        wake(0);
    }
    void handshake(Id id, transport::Response response) const noexcept {
        if (id != attachment_ || child_.state() != S::Starting)
            return;
        auto* hello = std::get_if<sidecar::Receipt>(&response);
        if (!hello || !hello->accepted || hello->body != spec_.id)
            return broken(UV_EPROTO);
        channel_.exchange<sidecar::Describe>(
            {}, spec_.activation_timeout, transport::ResponsePort{[self = access_, id](auto desc) {
                self->authenticated(id, transfer::move(desc));
            }});
    }
    void spawn(service::Step step) const noexcept {
        if (step.action != Action::spawn)
            return wake(UV_EINVAL);
        attachment_ = owner_->issue();
        if (!attachment_)
            return broken(UV_EOVERFLOW);
        auto opened = transport::open_pair();
        if (auto* rc = std::get_if<int>(&opened))
            return broken(*rc);
        auto sockets = std::get<transport::Pair>(transfer::move(opened));
        auto rights = transport::open_pair(SOCK_DGRAM);
        if (auto* rc = std::get_if<int>(&rights))
            return broken(*rc);
        auto delivery = std::get<transport::Pair>(transfer::move(rights));
        transfer_.reset(delivery.host.take());
        auto command = spec_.command;
        command.peer_fd = *delivery.child;
        command.private_fd = *sockets.child;
        auto plan = launch::local(transfer::move(command), spec_.policy, spec_.grants);
        if (!std::holds_alternative<plugin_child::Launch>(plan))
            return broken(UV_EPERM);
        if (auto rc = owner_->submit(
                [this](uv_loop_t* loop, transport::Socket host) noexcept {
                    return channel_.bind(loop, transfer::move(host), attachment_,
                                         spec_.contract.contains("consumes") ? demand_
                                                                             : transport::Demand{});
                },
                sockets.host.take()))
            return broken(rc);
        if (auto rc = owner_->submit(
                [this, step](uv_loop_t* loop, plugin_child::Launch spec) noexcept {
                    return child_.spawn(loop, step, transfer::move(spec),
                                        [self = access_](auto exit) { self->exited(exit); });
                },
                std::get<plugin_child::Launch>(transfer::move(plan))))
            return broken(rc);
        sockets.child.reset();
        channel_.exchange<sidecar::Handshake>(
            spec_.id, spec_.activation_timeout,
            transport::ResponsePort{[self = access_, id = attachment_](auto hello) {
                self->handshake(id, transfer::move(hello));
            }});
    }
    void shutdown(transport::Response result) const noexcept {
        if (child_.state() != S::Stopping)
            return;
        auto* drain = std::get_if<sidecar::Receipt>(&result);
        if (!drain || !drain->accepted) {
            cleanup_error_ = UV_EBUSY;
            return terminate();
        }
        channel_.exchange<sidecar::Shutdown>(
            {}, 1500, transport::ResponsePort{[self = access_](transport::Response reply) {
                auto* ack = std::get_if<sidecar::Receipt>(&reply);
                if (self->child_.state() != S::Stopping)
                    return;
                if (!ack || !ack->accepted) {
                    self->cleanup_error_ = UV_EIO;
                    return self->terminate();
                }
                self->kill_by_ = self->owner_->now() + self->spec_.shutdown_timeout;
            }});
    }

  public:
    Session(Loop owner, Declaration spec, std::function<void()> revoke = {})
        : owner_(transfer::move(owner)), spec_(transfer::move(spec)),
          revoke_(transfer::move(revoke)) {
        if (spec_.contract.contains("tool_observations") || spec_.contract.contains("tasks")) {
            auto pair = transport::open_pair(SOCK_DGRAM);
            if (auto* link = std::get_if<transport::Pair>(&pair)) {
                events_.host.reset(link->host.take());
                events_.child.reset(link->child.take());
            }
        }
    }
    bool replace(Declaration spec) const noexcept {
        if (!dormant() || !opening_.empty() || !closing_.empty() || holds_ ||
            !deliveries_.empty() || spec.id != spec_.id)
            return false;
        lease::access::make_rw(spec_).assign(transfer::move(spec));
        return true;
    }
    void listener(transport::Demand listener) {
        lease::access::make_rw(demand_).assign(transfer::move(listener));
    }
    std::string identity() const {
        return spec_.id;
    }
    std::string provider(std::string service) const {
        auto it = spec_.on_request.find(service);
        return it == spec_.on_request.end() ? std::string{} : it->second;
    }
    bool offers(std::string service) const {
        auto it = spec_.contract.find("provides");
        return it != spec_.contract.end() && std::ranges::find(*it, Json(service)) != it->end();
    }
    void published(std::function<Views()> views) {
        lease::access::make_rw(published_).assign(transfer::move(views));
    }
    bool recovering() const noexcept {
        return recovering_ && recovering_ == child_.generation();
    }
    bool unavailable() const noexcept {
        return recovering() || child_.state() == S::Waiting || child_.state() == S::Failed;
    }
    int notification() const noexcept {
        return events_.host ? *events_.host : -1;
    }
    Session(Session const&) = delete;
    Session& operator=(Session const&) = delete;
    Id attachment() const noexcept {
        return attachment_;
    }
    auto pending_requests() const noexcept {
        return channel_.pending();
    }
    bool active() const noexcept {
        return child_.admits(child_.generation()) && channel_.connected();
    }
    bool dormant() const noexcept {
        return child_.state() == S::Dormant;
    }
    bool resident() const noexcept {
        return spec_.policy.residency == launch::Residency::resident;
    }
    auto port() const noexcept {
        return access_;
    }
    void activate(Notify done) const noexcept {
        if (active()) {
            touched_ = owner_->now();
            return done(0);
        }
        if (child_.state() == S::Stopping && after_eviction_) {
            if (after_eviction_->size() >= 28)
                return done(UV_EBUSY);
            after_eviction_->push_back(transfer::move(done));
            return;
        }
        if (opening_.size() >= 28)
            return done(UV_EBUSY);
        if (child_.state() != S::Starting && !dormant())
            return done(UV_ENOTCONN);
        opening_.push_back(transfer::move(done));
        if (dormant())
            spawn(child_.launch());
    }
    Json admitted() const {
        return spec_.contract;
    }
    void retire(Notify done, bool idle = false) const noexcept {
        if (dormant())
            return done(0);
        closing_.push_back(transfer::move(done));
        if (child_.state() == S::Stopping) {
            if (!idle && after_eviction_) {
                auto waiting = std::exchange(after_eviction_, std::nullopt);
                complete(*transfer::move(waiting), UV_ECANCELED);
            }
            return;
        }
        if (idle)
            after_eviction_.emplace();
        bool graceful = active();
        auto step = child_.stop(child_.generation());
        if (step.action == Action::detached)
            return joined(0);
        if (step.action != Action::terminate)
            return joined(UV_EINVAL);
        kill_by_ = owner_->now() + 4000;
        wake(UV_ECANCELED);
        if (!graceful)
            return terminate();
        channel_.exchange<sidecar::Drain>({}, 1500,
                                          transport::ResponsePort{[self = access_](auto reply) {
                                              self->shutdown(transfer::move(reply));
                                          }});
    }
    void begin_sweep() const noexcept {
        ++sweeps_;
        ++sweep_serial_;
    }
    Notify take_probe() const noexcept {
        auto pending = after_sweep_->take();
        after_sweep_.reset();
        return pending;
    }
    void end_sweep() const noexcept {
        if (!sweeps_)
            return trace("unmatched deadline sweep", UV_EINVAL);
        if (!--sweeps_ && after_sweep_) {
            auto done = take_probe();
            if (!active() || owner_->now() >= probe_until_)
                return done(UV_EBUSY);
            probe(transfer::move(done), false, probe_until_);
        }
    }
    void probe(Notify done, bool eviction = false, Id until = 0) const noexcept {
        if (dormant() || child_.state() == S::Failed || child_.state() == S::Waiting)
            return done(0);
        if (!active() || holds_ || !deliveries_.empty())
            return done(UV_EBUSY);
        if (!until)
            until = owner_->now() + 1200;
        if (!eviction && sweeps_ && !after_sweep_ && owner_->now() < until) {
            probe_until_ = until;
            after_sweep_.emplace(transfer::move(done));
            return;
        }
        if (channel_.pending() || sweeps_)
            return done(UV_EBUSY);
        auto prev = touched_;
        auto silence = eviction && spec_.contract.contains("provides")
                           ? std::to_string(spec_.policy.idle_timeout_seconds)
                           : std::string{};
        channel_.exchange<sidecar::ProbeIdle>(
            transfer::move(silence), 1500,
            transport::ResponsePort{[self = access_, prev, eviction, until, sweep = sweep_serial_,
                                     done = transfer::move(done)](
                                        transport::Response response) mutable {
                auto* reply = std::get_if<sidecar::Receipt>(&response);
                if (!reply || !reply->accepted || (reply->body != "true" && reply->body != "false"))
                    return done(UV_EPROTO);
                if (!eviction && self->sweep_serial_ != sweep && self->active() &&
                    self->owner_->now() < until)
                    return self->probe(done.take(), false, until);
                done(reply->body == "true" && self->active() && !self->channel_.pending() &&
                             !self->holds_ && self->deliveries_.empty() && self->touched_ == prev
                         ? 0
                         : UV_EBUSY);
            }});
    }
    void tick(bool serving = false) const noexcept {
        Id now = owner_->now();
        if (after_sweep_ && now >= probe_until_)
            take_probe()(UV_EBUSY);
        if (kill_by_ && now >= kill_by_) {
            kill_by_ = 0;
            cleanup_error_ = UV_ETIMEDOUT;
            trace("shutdown timeout", cleanup_error_);
            return terminate();
        }
        if (child_.state() == S::Ready && !channel_.connected()) {
            trace("connection lost", channel_.disconnect_code());
            auto rc = child_.disconnect(child_.generation());
            if (rc && rc != UV_ESRCH)
                trace("disconnected child reap failed", rc);
            return;
        }
        if (!active() || resident() || serving || sweeps_ || holds_ || channel_.pending() ||
            !deliveries_.empty() || now - touched_ < 1000ULL * spec_.policy.idle_timeout_seconds)
            return;
        touched_ = now;
        probe(Notify{[self = access_](int rc) {
                  if (!rc)
                      self->retire(Notify{[self](int status) {
                                       if (status)
                                           self->trace("idle retirement failed", status);
                                   }},
                                   true);
                  else if (rc != UV_EBUSY)
                      self->trace("idle probe failed", rc);
              }},
              true);
    }
    bool transfer(int descriptor, Id link, bool staging = false) const noexcept {
        if ((!active() && !(staging && child_.state() == S::Starting)) || !transfer_ ||
            descriptor < 0 || !link || channel_.pending() >= 32)
            return false;
        // The private datagram carries exactly one descriptor and one correlation
        // number. All capability facts travel on the authenticated Portal stream.
        auto label = std::to_string(link);
        iovec bytes{label.data(), label.size()};
        alignas(cmsghdr) unsigned char control[CMSG_SPACE(sizeof(int))]{};
        msghdr m{};
        m.msg_iov = &bytes;
        m.msg_iovlen = 1;
        m.msg_control = control;
        m.msg_controllen = sizeof(control);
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
        } while (n < 0 && errno == EINTR);
        return n == static_cast<ssize_t>(label.size());
    }
    void hold() const noexcept {
        ++holds_;
    }
    void release() const noexcept {
        if (!holds_)
            return trace("unmatched release", UV_EINVAL);
        --holds_;
        touched_ = owner_->now();
    }
    bool reserve(std::string token) const {
        return active() && deliveries_.insert(transfer::move(token)).second;
    }
    bool reserved(std::string token) const {
        return deliveries_.contains(token);
    }
    void settle(std::string token) const {
        deliveries_.erase(token);
    }
    template <class M>
    Id request(std::string body, transport::Deadline timeout,
               transport::ResponsePort done) const noexcept {
        if (!active()) {
            done(transport::Trouble{UV_ENOTCONN, transport::wire::errc::transport_failed, false});
            return 0;
        }
        touched_ = owner_->now();
        return channel_.exchange<M>(
            transfer::move(body), timeout,
            transport::ResponsePort{[self = access_, done = transfer::move(done)](
                                        transport::Response response) mutable {
                self->touched_ = self->owner_->now();
                done(transfer::move(response));
            }});
    }
};
using Endpoint = lease::access::shared_access<Session const>;
}
