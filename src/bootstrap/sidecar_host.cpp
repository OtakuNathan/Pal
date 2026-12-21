#include "sidecar_host.hpp"
#include "mounted_review.hpp"
#include "sidecar_approval.hpp"
#include "sidecar_events.hpp"
#include "sidecar_channel.hpp"
#include "sidecar_text.hpp"
#include "../execution/snapshot_file_awaitable.hpp"
#include "pal_native/static_flow.hpp"
#include <executor/uv_executor.h>
#include <semaphore>
#include <charconv>

namespace pal::native_v1::bootstrap {
namespace sidecar_host {
using BindReply = FacetReplyOwner<ToolBindingOutcome>;
using Settlement = FacetReplyOwner<int>;
namespace snapshot_io = execution::snapshots::files;
class Directory;
using Bus = lease::access::shared_access<Directory const, lease::access::shared>;
class Directory final {
    std::unique_ptr<OwnerLoop> clock_ = std::make_unique<OwnerLoop>();
    Loop loop_ = lease::access::make_ro(std::as_const(*clock_));
    mutable Installation installation_;
    mutable std::vector<std::string> mounted_;
    mutable std::set<std::string> ordered_;
    void dependencies(std::string const& name, std::vector<std::string> const& deps) const {
        if (!deps.empty()) {
            ordered_.insert(name);
            ordered_.insert(deps.begin(), deps.end());
        }
    }
    Connections links_{loop_};
    mutable std::map<std::string, std::unique_ptr<Session>> sessions_;
    mutable std::map<Id, Snapshot> generations_;
    mutable std::vector<std::unique_ptr<Session>> retired_;
    mutable std::set<std::string> observing_;
    mutable std::map<std::string, std::string> overflow_;
    mutable std::string snapshot_;
    mutable Projections views_;
    mutable Origins origins_;
    mutable std::map<std::string, std::pair<std::string, Id>> loans_;
    mutable std::unique_ptr<TaskEventSource> initial_events_, initial_observations_;
    mutable std::map<Id, unsigned> acquisitions_;
    void acquired(std::string const& key, Id attachment, Id ticket, int rc) const noexcept {
        auto tally = acquisitions_.find(attachment);
        if (tally != acquisitions_.end() && !--tally->second)
            acquisitions_.erase(tally);
        auto it = sessions_.find(key);
        if (it == sessions_.end() || !it->second->active() ||
            it->second->attachment() != attachment)
            return;
        it->second->request<sidecar::Links>(
            Json{{"demand", ticket}, {"ready", !rc}}.dump(), 5000, [](transport::Response result) {
                auto* receipt = std::get_if<sidecar::Receipt>(&result);
                if (!receipt || !receipt->accepted)
                    std::fputs("peer acquisition receipt unavailable\n", stderr);
            });
    }
    bool admitted(Grant const& key) const noexcept {
        if (generations_.empty() || !uv_is_active(reinterpret_cast<uv_handle_t const*>(&timer_)))
            return false;
        auto const& members = generations_.rbegin()->second.installed;
        auto visible = [&](std::string const& name) {
            if (!name.starts_with("channel:"))
                return members.contains(name);
            auto session = sessions_.find(name);
            return session != sessions_.end() &&
                   std::ranges::any_of(presenters_, [&](auto const& pin) {
                       return pin.second.session == name &&
                              pin.second.attachment == session->second->attachment();
                   });
        };
        return visible(key.provider) && visible(key.consumer);
    }
    void listen(std::string id) const {
        sessions_.at(id)->listener([self = access_, id](sidecar::Request req) {
            auto source = self->sessions_.find(id);
            if (source == self->sessions_.end() || !source->second->active() ||
                source->second->attachment() != req.attachment)
                return;
            auto count = ++self->acquisitions_[req.attachment];
            auto done = [self, id, attachment = req.attachment, ticket = req.serial](int rc) {
                self->acquired(id, attachment, ticket, rc);
            };
            if (count > 8)
                return done(UV_EBUSY);
            Grant key{id, source->second->provider(req.body), std::move(req.body)};
            if (key.provider.starts_with("channel.")) {
                auto identity = key.provider.substr(8);
                key.provider.clear();
                for (auto const& [_, pin] : self->presenters_) {
                    auto pos = self->sessions_.find(pin.session);
                    if (pos == self->sessions_.end() || !pos->second->active() ||
                        pos->second->identity() != identity ||
                        pos->second->attachment() != pin.attachment ||
                        !pos->second->offers(key.service))
                        continue;
                    if (!key.provider.empty() && key.provider != pin.session)
                        return done(UV_EBUSY);
                    key.provider = pin.session;
                }
            }
            auto sink = self->sessions_.find(key.provider);
            if (!self->admitted(key) || sink == self->sessions_.end() ||
                !sink->second->offers(key.service))
                return done(UV_EACCES);
            auto server = sink->second->port();
            auto provider = key.provider;
            self->start_bound(provider, server,
                              [self, key = std::move(key), attachment = req.attachment, server,
                               done](int rc) mutable {
                                  auto current = self->sessions_.find(key.consumer);
                                  if (rc || current == self->sessions_.end() ||
                                      current->second->attachment() != attachment ||
                                      !current->second->active() || !self->admitted(key))
                                      return done(rc ? rc : UV_ECANCELED);
                                  self->links_.pair(std::move(key), current->second->port(), server,
                                                    done, true);
                              });
        });
    }
    void revoke(std::string const& id) const {
        links_.revoke(id);
        if (!id.empty() && installation_.observations == id)
            origins_.values.clear();
    }
    std::unique_ptr<TaskEventSource> source(std::string id) const noexcept {
        auto it = sessions_.find(id);
        if (it == sessions_.end() || it->second->notification() < 0)
            return {};
        int fd = ::fcntl(it->second->notification(), F_DUPFD_CLOEXEC, 3);
        if (fd < 0)
            return {};
        auto request = [self = access_, id](TaskQuery job, TaskResponsePort done) {
            return self->post(
                [self, id, job = std::move(job), done = std::move(done)]() mutable noexcept {
                    auto entry = self->sessions_.find(id);
                    if (entry == self->sessions_.end() || !entry->second->active()) {
                        if (job.claim.empty() && !job.selection)
                            return done({TaskPoll::empty, {}});
                        return done({});
                    }
                    auto port = entry->second->port();
                    auto attachment = port->attachment();
                    port->hold();
                    auto reply = [self, port, id, attachment, selection = bool(job.selection),
                                  done = std::move(done)](Json item) {
                        port->release();
                        if (!port->active() || port->attachment() != attachment)
                            return done({});
                        done(read_event(std::move(item), selection,
                                        id == self->installation_.observations ? &self->origins_
                                                                               : nullptr));
                    };
                    EventTransfer{port, attachment, bool(job.selection), {}, std::move(reply)}.pull(
                        event_query(std::move(job)));
                });
        };
        return std::make_unique<EventSource>(transport::Socket(new int(fd)), std::move(request));
    }
    mutable std::map<std::string, std::unique_ptr<BuiltinService>> builtin_;
    struct Invocation {
        Endpoint endpoint;
        Id attachment, serial;
        std::optional<PendingCard> card{};
        bool interrupted{};
    };
    using Call = std::pair<std::string, std::string>;
    mutable std::map<Call, Invocation> calls_;
    struct Routes {
        channel::UserRoute origin;
        channel::TaskDestinations defaults;
        std::optional<Presenter> display;
    };
    mutable std::map<std::string, Routes> turns_;
    mutable std::map<std::string, Presenter> presenters_;
    std::optional<Presenter> pin(channel::UserRoute const& route) const noexcept {
        auto found = presenters_.find(route.endpoint);
        if (found == presenters_.end() || found->second.kind != route.channel)
            return {};
        return found->second;
    }
    bool live(Call const& key) const noexcept {
        auto active = calls_.find(key);
        return active != calls_.end() && !active->second.interrupted &&
               active->second.endpoint->active() &&
               active->second.endpoint->attachment() == active->second.attachment;
    }
    static Json route(channel::UserRoute const& r) {
        return Json::array({r.endpoint, r.channel, r.reply_target, r.scope});
    }
    static Json routes(channel::TaskDestinations const& data) {
        auto rows = Json::array();
        for (auto const& r : data.routes)
            rows.push_back(route(r));
        return rows;
    }
    mutable uv_timer_t timer_{};
    mutable uv_async_t shutdown_{};
    mutable size_t remaining_{};
    mutable int cleanup_{};
    mutable std::string activation_error_;
    mutable std::set<std::string> unavailable_;
    mutable std::optional<flux_foundry::uv_executor> executor_;
    uv_thread_t thread_{};
    bool started_{};
    // Bootstrap-only rendezvous. No invocation, receipt or reload waits here.
    std::binary_semaphore ready_{0};
    std::variant<ToolFacetManifest, std::string> initial_{std::string("plugin startup incomplete")};
    Bus access_ = lease::access::make_ro<lease::access::shared>(std::as_const(*this));
    static void thread(void* context) noexcept {
        static_cast<Directory*>(context)->run();
    }
    static void tick(uv_timer_t* timer) noexcept {
        auto& self = *static_cast<Directory*>(timer->data);
        self.retired_.clear();
        for (auto const& [id, plugin] : self.sessions_)
            plugin->tick(self.links_.pairing(id));
    }
    static void drain(uv_async_t* signal) noexcept {
        auto& self = *static_cast<Directory*>(signal->data);
        self.executor_->close();
        self.retire();
        uv_close(reinterpret_cast<uv_handle_t*>(signal), nullptr);
    }
    void retire() const noexcept {
        uv_timer_stop(&timer_);
        links_.clear();
        observing_.clear();
        remaining_ = sessions_.size();
        if (!remaining_)
            return uv_close(reinterpret_cast<uv_handle_t*>(&timer_), nullptr);
        std::set<std::string> chain;
        for (auto const& name : mounted_)
            if (ordered_.contains(name) && sessions_.contains(name))
                chain.insert(name);
        for (auto const& [id, entry] : sessions_)
            if (!chain.contains(id))
                entry->retire([self = access_](int rc) { self->reaped(rc); });
        retire_dependency();
    }
    void reaped(int rc) const noexcept {
        if (rc)
            cleanup_ = rc;
        if (!--remaining_)
            uv_close(reinterpret_cast<uv_handle_t*>(&timer_), nullptr);
    }
    void retire_dependency() const noexcept {
        while (!mounted_.empty()) {
            auto name = std::move(mounted_.back());
            mounted_.pop_back();
            if (ordered_.contains(name) && sessions_.contains(name)) {
                sessions_.at(name)->retire([self = access_](int rc) {
                    self->reaped(rc);
                    self->retire_dependency();
                });
                return;
            }
        }
    }
    void discard_view(std::string id, Id revision) const noexcept {
        views_.erase({id, revision});
        auto process = sessions_.find(id);
        if (process == sessions_.end() || !process->second->active())
            return;
        process->second->request<sidecar::Projection>(
            Json{{"release", revision}}.dump(), 5000, [](transport::Response response) {
                auto* ack = std::get_if<sidecar::Receipt>(&response);
                if (!ack || !ack->accepted)
                    std::fputs("plugin projection release unconfirmed\n", stderr);
            });
    }
    void start_bound(std::string const& id, Endpoint endpoint, Notify done) const noexcept {
        if (id != installation_.tasks || !installation_.model_access)
            return endpoint->activate(std::move(done));
        sessions_.at(".access")->activate([endpoint, done = std::move(done)](int rc) mutable {
            if (rc)
                return done(rc);
            endpoint->activate(std::move(done));
        });
    }
    void project(std::string id, Id revision, Notify done) const noexcept {
        auto endpoint = sessions_.find(id)->second->port();
        start_bound(
            id, endpoint,
            [self = access_, endpoint, id, revision, done = std::move(done)](int rc) mutable {
                if (rc || !self->installation_.grants.find(id)->second.spec.contract.contains(
                              "projection"))
                    return done(rc);
                endpoint->request<sidecar::Projection>(
                    Json{{"revision", revision}}.dump(), 15000,
                    [self, id, revision,
                     done = std::move(done)](transport::Response result) mutable {
                        auto* receipt = std::get_if<sidecar::Receipt>(&result);
                        if (!receipt || !receipt->accepted)
                            return done(UV_EPROTO);
                        auto proposal = Json::parse(receipt->body, nullptr, false);
                        if (!valid_view(proposal, id)) {
                            self->discard_view(id, revision);
                            return done(UV_EINVAL);
                        }
                        self->views_.emplace(std::pair{id, revision}, std::move(proposal));
                        done(0);
                    });
            });
    }
    void run() noexcept {
        auto& loop = clock_->loop;
        auto failed = [&](std::string reason) {
            initial_ = std::move(reason);
            ready_.release();
        };
        if (uv_loop_init(&loop))
            return failed("plugin owner loop initialization failed");
        auto close = [&] {
            uv_run(&loop, UV_RUN_DEFAULT);
            executor_.reset();
            builtin_.clear();
            sessions_.clear();
            uv_run(&loop, UV_RUN_DEFAULT);
            if (auto status = uv_loop_close(&loop)) {
                std::fprintf(stderr, "plugin owner: uv_loop_close failed (%s)\n",
                             uv_err_name(status));
                cleanup_ = status;
            }
        };
        if (uv_timer_init(&loop, &timer_)) {
            close();
            return failed("plugin owner timer unavailable");
        }
        timer_.data = this;
        auto reject = [&](std::string error) {
            if (executor_)
                executor_->close();
            retire();
            close();
            failed(std::move(error));
        };
        if (uv_timer_start(&timer_, tick, 200, 200))
            return reject("plugin owner timer failed");
        std::map<std::string, Id> members;
        for (auto const& [id, p] : installation_.grants) {
            if (p.create) {
                if (p.enabled)
                    builtin_.emplace(id, p.create(loop_));
            } else
                sessions_.emplace(
                    id, std::make_unique<Session>(loop_, p.spec,
                                                  [self = access_, id]() { self->revoke(id); }));
            if (!p.create)
                listen(id);
            if (p.spec.contract.contains("projection"))
                sessions_.at(id)->published([self = access_, id] {
                    std::vector<std::pair<Id, Json>> bindings;
                    for (auto const& [key, value] : self->views_)
                        if (key.first == id)
                            bindings.emplace_back(key.second, value);
                    return bindings;
                });
            dependencies(id, p.dependencies);
            if (p.enabled)
                members.emplace(id, 1);
            if (p.spec.contract.contains("observations"))
                observing_.insert(id);
        }
        if (installation_.model_access) {
            sessions_.emplace(".access",
                              std::make_unique<Session>(loop_, *installation_.model_access));
            ordered_.insert(".access");
            ordered_.insert(installation_.tasks);
            mounted_.push_back(".access");
        }
        auto open_session = [&](std::string const& id) {
            ++remaining_;
            project(id, 1, [self = access_, id](int code) {
                if (!code) {
                    --self->remaining_;
                    return;
                }
                auto const& definition = self->installation_.grants.at(id);
                auto const& service = definition.spec;
                if (!definition.entry.empty() && !service.scoped_manifest &&
                    !service.contract.contains("execution_surface") &&
                    !service.contract.contains("tasks") &&
                    !service.contract.contains("tool_observations")) {
                    self->unavailable_.insert(id);
                    std::fprintf(
                        stderr,
                        "plugin %s startup handshake failed (%s), left detached for repair\n",
                        id.c_str(), uv_strerror(code));
                    self->sessions_.at(id)->retire([self, id](int retired) {
                        --self->remaining_;
                        if (retired)
                            std::fprintf(stderr, "plugin %s startup cleanup failed (%s)\n",
                                         id.c_str(), uv_strerror(retired));
                    });
                    return;
                }
                --self->remaining_;
                if (self->activation_error_.empty())
                    self->activation_error_ = "startup handshake failed for " + id;
            });
        };
        for (auto const& [id, p] : sessions_)
            if (p->resident() && members.contains(id) && !ordered_.contains(id))
                open_session(id);
        // The roster is dependency-first. Only dependent residents need ordered readiness.
        for (auto const& c : installation_.candidates) {
            if (!members.contains(c.id))
                continue;
            if (std::ranges::any_of(c.dependencies, [this](auto const& dep) {
                    return unavailable_.contains(dep);
                })) {
                unavailable_.insert(c.id);
                std::fprintf(stderr, "plugin %s suspended because a dependency failed at startup\n",
                             c.id.c_str());
                continue;
            }
            mounted_.push_back(c.id);
            auto entry = sessions_.find(c.id);
            if (ordered_.contains(c.id) && entry != sessions_.end() && entry->second->resident()) {
                open_session(c.id);
                while (remaining_)
                    uv_run(&loop, UV_RUN_ONCE);
                if (!activation_error_.empty())
                    break;
            }
        }
        while (remaining_)
            uv_run(&loop, UV_RUN_ONCE);
        if (!activation_error_.empty())
            return reject(std::move(activation_error_));
        for (auto const& id : unavailable_) {
            members.erase(id);
            observing_.erase(id);
            std::erase(mounted_, id);
        }
        for (auto& [id, p] : installation_.grants)
            if (p.spec.scoped_manifest)
                p.spec.contract = sessions_.at(id)->admitted();
        if (!installation_.observations.empty() &&
            !(initial_observations_ = source(installation_.observations)))
            return reject("observation stream unavailable");
        if (!installation_.tasks.empty() && members.contains(installation_.tasks) &&
            !(initial_events_ = source(installation_.tasks)))
            return reject("task stream unavailable");
        auto compiled = compile(installation_, std::move(members), 1, views_);
        if (auto* reason = std::get_if<std::string>(&compiled))
            return reject(std::move(*reason));
        auto initial = std::get<Publication>(std::move(compiled));
        generations_.emplace(1, std::move(initial.snapshot));
        executor_.emplace(std::nothrow, &loop, 256, 32);
        if (executor_->error())
            return reject("plugin owner executor unavailable");
        if (uv_async_init(&loop, &shutdown_, drain))
            return reject("plugin owner shutdown unavailable");
        shutdown_.data = this;
        initial.manifest.unavailable_on_start.assign(unavailable_.begin(), unavailable_.end());
        unavailable_.clear();
        initial_ = std::move(initial.manifest);
        ready_.release();
        close();
    }
    void present(Call key, std::string operation, std::string prompt,
                 std::optional<double> deadline, Decide done) const noexcept {
        auto turn = turns_.find(key.first);
        if (!live(key))
            return done(Consent::cancelled);
        if (turn == turns_.end() || !turn->second.display || prompt.size() > 65536 ||
            prompt.find('\0') != prompt.npos)
            return done(Consent::unavailable);
        auto display = *turn->second.display;
        auto owner = sessions_.find(display.session);
        if (owner == sessions_.end() || pin(turn->second.origin) != display ||
            owner->second->attachment() != display.attachment)
            return done(Consent::cancelled);
        auto target = route(turn->second.origin);
        operation =
            Json::array({display.ticket, display.attachment, std::move(operation), target}).dump();
        auto permit = std::make_unique<execution::Approval>(operation);
        auto issued = permit->issue(prompt, deadline);
        if (issued != execution::Approval::Issue::ready)
            return done(issued == execution::Approval::Issue::expired ? Consent::expired
                                                                      : Consent::unavailable);
        auto card = Json{{"op", "present"},
                         {"ticket", display.ticket},
                         {"identity", permit->identity()},
                         {"text", prompt},
                         {"expires", deadline ? Json(permit->expires_at()) : Json(nullptr)},
                         {"route", std::move(target)}}
                        .dump();
        transport::Deadline timeout;
        if (deadline)
            timeout = static_cast<Id>(permit->remaining() * 1000) + 3000;
        auto serial = owner->second->request<sidecar::Decision>(
            std::move(card), timeout,
            [self = access_, display, key, permit = std::move(permit),
             operation = std::move(operation), prompt = std::move(prompt),
             done = std::move(done)](transport::Response response) mutable {
                auto call = self->calls_.find(key);
                if (call != self->calls_.end())
                    call->second.card.reset();
                auto turn = self->turns_.find(key.first);
                auto result = self->live(key) && turn != self->turns_.end() &&
                                      self->pin(turn->second.origin) == display
                                  ? decision_body(permit->identity(), std::move(response))
                                  : Consent::cancelled;
                done(permit->settle(permit->identity(), std::move(operation), std::move(prompt),
                                    result));
            });
        if (serial)
            calls_.at(key).card.emplace(std::move(display), serial);
    }
    using DiskResult = flux_foundry::result_t<snapshot_io::Completion, snapshot_io::FlowFailure>;
    mutable std::map<Id, Once<snapshot_io::Completion>> disk_;
    mutable std::map<std::string, snapshot_io::RetractBatch> adopted_;
    struct DiskReceiver {
        using value_type = DiskResult;
        Bus owner;
        Id ticket;
        void emplace(DiskResult&& result) noexcept {
            auto joined = owner->disk_.extract(ticket);
            if (!joined.empty())
                joined.mapped()(result.has_value()
                                    ? std::move(result.value())
                                    : snapshot_io::Completion{
                                          snapshot_io::WorkExtent::not_submitted, UV_ENOMEM});
        }
    };
    void snapshot_work(snapshot_io::Operation operation,
                       Once<snapshot_io::Completion> done) const noexcept {
        using namespace snapshot_io;
        static constexpr auto blueprint = flux_foundry::make_blueprint<Job, FlowFailure>() |
                                          ff_static::await_inline<FileAwaitable>() |
                                          flux_foundry::end();
        auto ticket = clock_->issue();
        if (!ticket)
            return done({WorkExtent::not_submitted, UV_EOVERFLOW});
        disk_.emplace(ticket, std::move(done));
        auto receiver = DiskReceiver{access_, ticket};
        auto runner = flux_foundry::make_runner_view(blueprint, receiver);
        if (!runner(Job{&clock_->loop, std::move(operation)}))
            receiver.emplace(
                flux_foundry::error_t<FlowFailure>{FlowFailure{FlowFailure::Kind::allocation}});
    }
    static bool written(snapshot_io::Completion const& result) noexcept {
        return result.extent == snapshot_io::WorkExtent::completed && !result.backend_status &&
               result.failure.ok();
    }
    void finish_invocation(Call key, std::string id, Endpoint port, ToolReplyOwner done,
                           transport::Response result) const noexcept {
        if (id == installation_.observations) {
            if (auto* receipt = std::get_if<sidecar::Receipt>(&result);
                receipt && receipt->accepted) {
                auto value = Json::parse(receipt->body, nullptr, false);
                if (value.is_object() && value.contains("detail"))
                    origins_.release(value["detail"]);
            }
        }
        calls_.erase(key);
        port->release();
        auto decoded = decode(id, port, std::move(result));
        if (auto* invalid = std::get_if<RejectedDelivery>(&decoded)) {
            auto token = std::move(invalid->token);
            return (void)port->request<sidecar::Abort>(
                token, 5000,
                [port, token, id = std::move(id), done = std::move(done)](auto result) mutable {
                    auto* ack = std::get_if<sidecar::Receipt>(&result);
                    if (ack && ack->accepted) {
                        port->settle(token);
                        return done->finish(failure(
                            id, "invalid_plugin_reply",
                            "Invalid plugin receipt. Verify the effect before retrying.", true));
                    }
                    done->finish(failure(
                        id, "plugin_abort_unconfirmed",
                        "Invalid plugin receipt. Cleanup was not confirmed. Inspect plugin state before retrying.",
                        true));
                });
        }
        auto reply = std::get<ToolFacetInvokeReply>(std::move(decoded));
        if (!reply.transport_ok || !reply.delivery_token || reply.captures.empty())
            return done->finish(std::move(reply));
        snapshot_io::AdoptBatch job{installation_.root, std::move(id), {}};
        for (auto const& c : reply.captures)
            job.expected.push_back({c.id, {}, c.digest, c.bytes, key.second, c.coverage});
        snapshot_work(
            std::move(job), [self = access_, reply = std::move(reply),
                             done = std::move(done)](snapshot_io::Completion result) mutable {
                if (result.adopted)
                    self->adopted_.emplace(*reply.delivery_token, std::move(*result.adopted));
                if (!written(result) || !result.adopted) {
                    reply.transport_ok = false;
                    reply.diagnostic =
                        "private snapshot transfer failed at stage " +
                        std::to_string(int(result.failure.stage)) + " (code " +
                        std::to_string(int(result.failure.code)) + ", io " +
                        std::to_string(result.backend_status ? result.backend_status
                                                             : result.failure.system_error) +
                        ", cleanup " + std::to_string(result.failure.cleanup_error) + ")";
                }
                done->finish(std::move(reply));
            });
    }
    void deny(Call key, std::string id, ToolReplyOwner done, Consent result) const noexcept {
        auto call = calls_.extract(key);
        if (!call.empty())
            call.mapped().endpoint->release();
        done->finish(*invocation_failure("approval_" + std::string(decision_text(result)),
                                         std::move(id), {}));
    }
    void resume(Call key, std::string id, Endpoint endpoint, ToolReplyOwner done, Id serial,
                Consent answer) const noexcept {
        if (!live(key))
            return deny(key, std::move(id), std::move(done), Consent::cancelled);
        auto payload =
            Json{{"op", "resume"}, {"serial", serial}, {"decision", decision_text(answer)}}.dump();
        endpoint->request<sidecar::Decision>(
            std::move(payload), std::nullopt,
            [self = access_, key, id = std::move(id), endpoint,
             done = std::move(done)](transport::Response result) mutable {
                self->finish_invocation(std::move(key), std::move(id), endpoint, std::move(done),
                                        std::move(result));
            });
    }
    void dispatch(Call key, std::string id, Endpoint endpoint, std::string body, bool delegated,
                  ToolReplyOwner done) const noexcept {
        if (!live(key))
            return deny(key, std::move(id), std::move(done), Consent::cancelled);
        auto binding =
            delegated ? std::to_string(endpoint->attachment()) + ":" + body : std::string{};
        // Invoke and post-approval resume await tool completion. Only the provider
        // knows its execution budget. Cancellation travels on its own serial.
        auto serial = endpoint->request<sidecar::Invoke>(
            std::move(body), std::nullopt,
            [self = access_, key, id = std::move(id), endpoint, done = std::move(done),
             binding = std::move(binding)](transport::Response result) mutable {
                auto* receipt = std::get_if<sidecar::Receipt>(&result);
                if (!binding.empty() && receipt && !receipt->accepted &&
                    receipt->body.starts_with("approval:")) {
                    auto request = Json::parse(receipt->body.substr(9), nullptr, false);
                    auto resume = [self, key, id = std::move(id), endpoint, done = std::move(done),
                                   serial = receipt->serial](Consent answer) mutable {
                        self->resume(key, std::move(id), endpoint, std::move(done), serial, answer);
                    };
                    if (!request.is_array() || request.size() != 2 || !request[0].is_string() ||
                        (!request[1].is_number() && !request[1].is_null()))
                        return resume(Consent::unavailable);
                    return self->present(key, std::move(binding), request[0].get<std::string>(),
                                         request[1].is_null()
                                             ? std::nullopt
                                             : std::optional{request[1].get<double>()},
                                         std::move(resume));
                }
                self->finish_invocation(std::move(key), std::move(id), endpoint, std::move(done),
                                        std::move(result));
            });
        if (serial)
            calls_.at(key).serial = serial;
    }
    void authorize(Call key, std::string id, Endpoint endpoint, Json body,
                   execution::admission::Rule rule, ToolReplyOwner done,
                   bool allowed) const noexcept {
        using Action = execution::admission::Decision;
        using Mode = execution::admission::Consent;
        auto choice = rule.decide(rule.plugin_policy,
                                  rule.consent == Mode::required     ? "required"
                                  : rule.consent == Mode::on_request ? "on_request"
                                                                     : "none",
                                  allowed);
        if (choice == Action::deny)
            return deny(key, std::move(id), std::move(done), Consent::denied);
        if (choice != Action::prompt)
            return dispatch(key, std::move(id), endpoint, body.dump(), choice == Action::delegate,
                            std::move(done));
        auto prompt = "Allow " + body["alias"].get<std::string>() + " once?\n" +
                      body["arguments"].dump(-1, ' ', true);
        auto binding = std::to_string(endpoint->attachment()) + ":" + body.dump();
        present(key, std::move(binding), std::move(prompt), std::nullopt,
                [self = access_, key, id = std::move(id), endpoint, body = std::move(body),
                 done = std::move(done)](Consent answer) mutable {
                    if (answer != Consent::approved)
                        return self->deny(key, std::move(id), std::move(done), answer);
                    self->dispatch(key, std::move(id), endpoint, body.dump(), false,
                                   std::move(done));
                });
    }
    void submit(std::string id, Endpoint endpoint, ToolFacetInvokeRequest input,
                ToolReplyOwner reply) const noexcept {
        auto args = Json::parse(input.arguments_json, nullptr, false);
        if (!args.is_object())
            return reply->finish(
                *invocation_failure("invalid_arguments", id, "Arguments must be a JSON object."));
        auto key = Call{input.turn_id, input.call_id};
        Json body = {{"alias", input.alias},         {"canonical", input.canonical},
                     {"arguments", std::move(args)}, {"mode", input.mode},
                     {"turn", input.turn_id},        {"call", input.call_id},
                     {"round", input.round_index},   {"index", input.call_index},
                     {"count", input.batch_size}};
        auto generation = generations_.find(input.generation);
        if (generation == generations_.end() || !generation->second.installed.contains(id))
            return reply->finish(
                failure(id, "stale_generation", "Inspect the current plugin catalogue.", false));
        body["revision"] = generation->second.installed.find(id)->second;
        auto const& declaration = installation_.grants.find(id)->second.spec.contract;
        if (declaration.contains("consumes")) {
            Json peers = Json::object(), revisions = Json::object();
            for (auto const& grant : installation_.links) {
                auto source = generation->second.installed.find(grant.provider);
                if (grant.consumer != id || source == generation->second.installed.end())
                    continue;
                peers[grant.service].push_back(grant.provider);
                revisions[grant.provider] = source->second;
            }
            body["peers"] = std::move(peers);
            body["peer_revisions"] = std::move(revisions);
        }
        if (auto turn = turns_.find(input.turn_id);
            turn != turns_.end() && id == installation_.tasks)
            body["source_channel"] = turn->second.origin.endpoint;
        if (auto turn = turns_.find(input.turn_id);
            turn != turns_.end() && declaration.contains("turn_destinations") &&
            std::ranges::find(declaration["turn_destinations"], Json(input.alias)) !=
                declaration["turn_destinations"].end()) {
            body["destinations"] =
                Json::array({route(turn->second.origin), routes(turn->second.defaults)});
        }
        if (input.transform)
            body["transform"] = {{"ok", input.transform->completed},
                                 {"text", std::move(input.transform->text)}};
        auto [at, added] = calls_.emplace(key, Invocation{endpoint, endpoint->attachment(), 0});
        if (!added)
            return reply->finish(
                failure(id, "duplicate_invocation",
                        "Call already in progress. Inspect its status before retrying.", true));
        if (auto turn = turns_.find(input.turn_id);
            turn != turns_.end() && id == installation_.observations) {
            auto token = loop_->issue();
            if (!token || origins_.values.size() >= 4096) {
                calls_.erase(key);
                return reply->finish(failure(id, "observation_limit",
                                             "Finish active background sessions and retry.",
                                             false));
            }
            origins_.values.emplace(token, turn->second.origin);
            body["origin"] = token;
        }
        endpoint->hold();
        auto rule = generation->second.routes.at(input.alias).rule;
        if (!rule.plugin_policy)
            return authorize(key, std::move(id), endpoint, std::move(body), std::move(rule),
                             std::move(reply), true);
        auto request = Json{{"op", "policy"}, {"call", body}}.dump();
        endpoint->request<sidecar::Decision>(
            std::move(request), 5000,
            [self = access_, key, id = std::move(id), endpoint, body = std::move(body),
             rule = std::move(rule), done = std::move(reply)](transport::Response result) mutable {
                auto* answer = std::get_if<sidecar::Receipt>(&result);
                self->authorize(key, std::move(id), endpoint, std::move(body), std::move(rule),
                                std::move(done),
                                answer && answer->accepted && answer->body == "true");
            });
    }
    void publish(Compiled compiled, BindReply reply, std::string changed) const noexcept {
        if (auto* error = std::get_if<std::string>(&compiled))
            return reply->finish(std::move(*error));
        auto publication = std::get<Publication>(std::move(compiled));
        auto attaching = publication.snapshot.installed.contains(changed);
        auto task = !changed.empty() && installation_.tasks == changed;
        std::unique_ptr<TaskEventSource> stream;
        if (task && attaching && !(stream = source(changed)))
            return reply->finish(std::string("task stream unavailable"));
        if (!generations_.emplace(publication.manifest.generation, std::move(publication.snapshot))
                 .second)
            return reply->finish(std::string("duplicate tool generation"));
        if (attaching) {
            if (std::ranges::find(mounted_, changed) == mounted_.end())
                mounted_.push_back(changed);
            if (installation_.grants.at(changed).spec.contract.contains("observations"))
                observing_.insert(changed);
        } else {
            std::erase(mounted_, changed);
            observing_.erase(changed);
        }
        if (task)
            return reply->finish(TaskBinding{std::move(publication.manifest), std::move(stream)});
        reply->finish(std::move(publication.manifest));
    }
    std::string provider(std::string_view entry) const {
        for (auto const& [id, p] : installation_.grants)
            if (p.entry == entry)
                return id;
        return {};
    }
    void change(ToolBindingChange request, BindReply reply) const noexcept {
        auto id = provider(request.provider);
        auto current = generations_.find(request.base);
        constexpr std::string_view prefix = "pal.plugins_builtin.", suffix = ".native_tools";
        auto fresh = id.empty() && request.attach && request.discovered &&
                     request.provider.starts_with(prefix) && request.provider.ends_with(suffix) &&
                     request.provider.size() > prefix.size() + suffix.size();
        if (fresh)
            id = request.provider.substr(prefix.size(),
                                         request.provider.size() - prefix.size() - suffix.size());
        if (id.empty() || current == generations_.end() || request.generation <= request.base ||
            generations_.contains(request.generation))
            return reply->finish(std::string("unknown plugin or stale generation"));
        auto members = current->second.installed;

        if (request.attach && !members.contains(id) &&
            (fresh || !installation_.grants.at(id).create)) {
            auto entry = std::ranges::find(installation_.candidates, id,
                                           &ToolServiceProviders::Candidate::id);
            if (fresh &&
                (entry != installation_.candidates.end() || installation_.grants.contains(id)))
                return reply->finish(std::string("occupied plugin identity"));
            if (!fresh && entry == installation_.candidates.end())
                return reply->finish(std::string("missing installed plugin"));
            auto facts =
                fresh ? ToolServiceProviders::Candidate{id, request.discovered->version, true,
                                                        request.discovered->dependencies,
                                                        request.discovered->controls}
                      : *entry;
            for (auto const& name : facts.dependencies)
                if (!members.contains(name))
                    return reply->finish(std::string("missing plugin dependency: ") + name);
            auto plan = recheck(installation_, facts, fresh);
            if (auto* failure = std::get_if<std::string>(&plan))
                return reply->finish(std::move(*failure));
            auto definition = std::get<Provider>(std::move(plan));
            if (fresh) {
                installation_.discovered.insert(id);
                dependencies(id, facts.dependencies);
                installation_.candidates.push_back(std::move(facts));
                sessions_.emplace(
                    id, std::make_unique<Session>(loop_, definition.spec,
                                                  [self = access_, id] { self->revoke(id); }));
                listen(id);
            } else if (!sessions_.at(id)->replace(definition.spec))
                return reply->finish(std::string("plugin still retiring"));
            installation_.grants.insert_or_assign(id, std::move(definition));
        }
        if (request.attach)
            members.insert_or_assign(id, request.generation);
        else
            members.erase(id);
        auto const& definition = installation_.grants.find(id)->second;
        if (request.attach && definition.spec.contract.contains("projection")) {
            project(id, request.generation,
                    [self = access_, id, revision = request.generation,
                     members = std::move(members), reply = std::move(reply)](int rc) mutable {
                        if (rc)
                            return reply->finish(std::string("plugin projection refused: ") +
                                                 uv_strerror(rc));
                        auto prepared = compile(self->installation_, std::move(members), revision,
                                                self->views_);
                        if (std::holds_alternative<std::string>(prepared))
                            self->discard_view(id, revision);
                        self->publish(std::move(prepared), std::move(reply), id);
                    });
            return;
        }
        auto candidate = compile(installation_, std::move(members), request.generation, views_, id);
        if (definition.create) {
            if (request.attach && !builtin_.contains(id) &&
                std::holds_alternative<Publication>(candidate))
                builtin_.emplace(id, definition.create(loop_));
            return publish(std::move(candidate), std::move(reply), id);
        }
        auto& process = sessions_.find(id)->second;
        if (!request.attach || !process->resident() ||
            std::holds_alternative<std::string>(candidate))
            return publish(std::move(candidate), std::move(reply), id);
        start_bound(id, process->port(),
                    [self = access_, id, proposal = std::move(candidate),
                     answer = std::move(reply)](int rc) mutable {
                        if (rc)
                            return answer->finish(std::string("plugin activation failed: ") +
                                                  uv_strerror(rc));
                        self->publish(std::move(proposal), std::move(answer), id);
                    });
    }
    void change(ToolBindingProbe request, BindReply reply) const noexcept {
        auto id = provider(request.provider);
        auto current = generations_.find(request.generation);
        if (id.empty() || current == generations_.end() || !current->second.installed.contains(id))
            return reply->finish(std::string("idle probe generation unavailable"));
        if (auto local = builtin_.find(id); local != builtin_.end())
            return reply->finish(ToolBindingIdle{request.generation, local->second->idle()});
        sessions_.find(id)->second->probe(
            [gen = request.generation, answer = std::move(reply)](int rc) mutable {
                if (rc && rc != UV_EBUSY)
                    return answer->finish(std::string("plugin idle probe failed"));
                answer->finish(ToolBindingIdle{gen, !rc});
            });
    }
    void change(ToolBindingRelease request, BindReply reply) const noexcept {
        auto past = generations_.find(request.generation);
        if (past == generations_.end() || generations_.size() < 2)
            return reply->finish(std::string("tool generation not held"));
        auto old = std::move(past->second.installed);
        generations_.erase(past);
        // Each generation change affects a single plugin. Dependency changes
        // are individual generation changes ordered by the existing Hub batch.
        for (auto const& [id, rev] : old) {
            if (views_.contains({id, rev}) &&
                std::ranges::none_of(generations_, [&](auto const& g) {
                    auto entry = g.second.installed.find(id);
                    return entry != g.second.installed.end() && entry->second == rev;
                })) {
                if (std::ranges::any_of(generations_, [&](auto const& g) {
                        return g.second.installed.contains(id);
                    }))
                    discard_view(id, rev);
                else
                    views_.erase({id, rev});
            }
            if (std::ranges::any_of(generations_,
                                    [&](auto const& g) { return g.second.installed.contains(id); }))
                continue;
            if (builtin_.erase(id))
                continue;
            links_.revoke(id);
            sessions_.find(id)->second->retire([self = access_, id, gen = request.generation,
                                                answer = std::move(reply)](int rc) mutable {
                auto finish = [id, rc, gen, answer = std::move(answer)](int cleanup) mutable {
                    if (rc || cleanup)
                        return answer->finish(std::string("plugin cleanup failed for ") + id +
                                              ": " + uv_strerror(rc ? rc : cleanup));
                    answer->finish(ToolBindingReleased{gen});
                };
                if (id == self->installation_.tasks && self->installation_.model_access)
                    self->sessions_.at(".access")->retire(std::move(finish));
                else
                    finish(0);
            });
            return;
        }
        reply->finish(ToolBindingReleased{request.generation});
    }

  public:
    explicit Directory(Installation installation) : installation_(std::move(installation)) {}
    ~Directory() {
        if (started_ && !close())
            std::fputs("plugin host cleanup failed\n", stderr);
    }
    std::variant<ToolFacetManifest, std::string> open() noexcept {
        if (uv_thread_create(&thread_, thread, this))
            return std::string("failed to start plugin owner");
        started_ = true;
        ready_.acquire();
        if (std::holds_alternative<std::string>(initial_)) {
            if (uv_thread_join(&thread_))
                std::fputs("plugin owner startup join failed\n", stderr);
            started_ = false;
        }
        return std::move(initial_);
    }
    bool close() noexcept {
        if (!started_)
            return !cleanup_;
        if (uv_async_send(&shutdown_) || uv_thread_join(&thread_))
            return false;
        started_ = false;
        return !cleanup_;
    }
    auto port() const noexcept {
        return access_;
    }
    auto take_events() noexcept {
        return std::move(initial_events_);
    }
    auto take_observations() noexcept {
        return std::move(initial_observations_);
    }
    template <class F> bool post(F job) const noexcept {
        flux_foundry::task_wrapper_sbo task{std::move(job)};
        return executor_ && executor_->try_dispatch_batch(&task, 1) == 1;
    }
    void device(DeviceCall call, DeviceDone done) const noexcept {
        if (call.method == sidecar::Review::id) {
            if (!call.key.empty() || installation_.tasks.empty() ||
                std::ranges::find(mounted_, installation_.tasks) == mounted_.end())
                return done({});
            call.key = installation_.tasks;
        }
        if (call.method == sidecar::Text::id) {
            auto it = loans_.find(call.key);
            if (it == loans_.end())
                return done({});
            auto attached = sessions_.find(it->second.first);
            if (attached == sessions_.end() || attached->second->attachment() != it->second.second)
                return done({});
            call.key = it->second.first;
        }
        auto entry = sessions_.find(call.key);
        if (call.launch) {
            if (entry == sessions_.end()) {
                if (!call.launch->policy.idle_timeout_seconds ||
                    (call.launch->policy.residency != launch::Residency::resident &&
                     call.method != sidecar::Tokenize::id))
                    return done({});
                auto observes = call.launch->contract.contains("observations");
                entry = sessions_
                            .emplace(call.key,
                                     std::make_unique<Session>(loop_, std::move(*call.launch),
                                                               [self = access_, id = call.key]() {
                                                                   self->links_.revoke(id);
                                                               }))
                            .first;
                listen(call.key);
                if (observes)
                    observing_.insert(call.key);
            }
            call.launch.reset();
            auto port = entry->second->port();
            port->activate([self = access_, call = std::move(call), port,
                            done = std::move(done)](int rc) mutable {
                if (rc)
                    return done({});
                if (!self->snapshot_.empty() && self->observing_.contains(call.key))
                    self->event(call.key, port, self->snapshot_);
                self->device(std::move(call), std::move(done));
            });
            return;
        }
        if (entry == sessions_.end())
            return done({});
        auto port = entry->second->port();
        if (!call.method) {
            auto key = std::move(call.key);
            observing_.erase(key);
            std::erase_if(presenters_,
                          [&](auto const& item) { return item.second.session == key; });
            overflow_.erase(key);
            links_.revoke(key);
            port->retire([self = access_, key, done = std::move(done)](int rc) mutable {
                auto it = self->sessions_.find(key);
                if (it == self->sessions_.end())
                    return done({});
                self->retired_.push_back(std::move(it->second));
                self->sessions_.erase(it);
                done(rc ? Reply{} : Reply{"0"});
            });
            return;
        }
        if (!port->active() || (call.stream && !port->transfer(*call.stream, call.link)) ||
            (call.echo && !port->transfer(*call.echo, call.link)))
            return done({});
        std::optional<Presenter> display;
        if (call.method == sidecar::Configure::id && call.key.starts_with("channel:")) {
            auto data = Json::parse(call.message, nullptr, false);
            if (data.is_object() && data.contains("ticket") && data.contains("op")) {
                auto ticket = data["ticket"].get<std::string>();
                if (data["op"] == "open")
                    display.emplace(call.key, ticket, data["endpoint"].get<std::string>(),
                                    data["kind"].get<std::string>(), port->attachment());
                if (data["op"] == "close") {
                    std::erase_if(presenters_, [&](auto const& item) {
                        return item.second.ticket == ticket && item.second.session == call.key;
                    });
                    if (std::ranges::none_of(presenters_, [&](auto const& e) {
                            return e.second.session == call.key;
                        }))
                        links_.revoke(call.key);
                }
            }
        }
        auto finish = [self = access_, display = std::move(display),
                       done = std::move(done)](transport::Response response) mutable {
            auto* value = std::get_if<sidecar::Receipt>(&response);
            if (!value || !value->accepted)
                return done({});
            if (display)
                self->presenters_.insert_or_assign(display->endpoint, *display);
            done(std::move(value->body));
        };
        switch (call.method) {
#define DEVICE_METHOD(M)                                                                           \
    case sidecar::M::id:                                                                           \
        port->request<sidecar::M>(std::move(call.message), call.deadline, std::move(finish));      \
        break
            DEVICE_METHOD(Configure);
            DEVICE_METHOD(Deliver);
            DEVICE_METHOD(Menu);
            DEVICE_METHOD(Recall);
            DEVICE_METHOD(Review);
            DEVICE_METHOD(Text);
            DEVICE_METHOD(Mutation);
            DEVICE_METHOD(Tokenize);
            DEVICE_METHOD(Task);
            DEVICE_METHOD(Decision);
            DEVICE_METHOD(Attachment);
            DEVICE_METHOD(Receive);
#undef DEVICE_METHOD
        default:
            finish(transport::Trouble{UV_EINVAL, transport::wire::errc::invalid_value, false});
        }
    }
    void event(std::string const& id, Endpoint port, std::string wire) const noexcept {
        if (!port->active())
            return;
        if (port->pending_requests() >= 16) {
            overflow_[id] = snapshot_;
            return;
        }
        port->request<sidecar::Observation>(
            std::move(wire), 5000, [self = access_, id, port](transport::Response response) {
                auto* receipt = std::get_if<sidecar::Receipt>(&response);
                if (!receipt || !receipt->accepted)
                    std::fputs("plugin observation not accepted\n", stderr);
                if (auto pending = self->overflow_.extract(id);
                    !pending.empty() && !pending.mapped().empty() && self->observing_.contains(id))
                    self->event(id, port, std::move(pending.mapped()));
            });
    }
    void observe(std::string wire) const noexcept {
        auto item = Json::parse(wire, nullptr, false);
        if (!item.is_object())
            return;
        if (item.contains("topic") && item["topic"] == "runtime.snapshot")
            snapshot_ = wire;
        else if (item.contains("state"))
            snapshot_ =
                Json{{"topic", "runtime.snapshot"}, {"event", std::move(item["state"])}}.dump();
        for (auto const& id : observing_) {
            auto entry = sessions_.find(id);
            if (entry != sessions_.end() && entry->second->active())
                event(id, entry->second->port(), wire);
        }
    }
    void bindings(ToolBindingWork job, BindReply reply) const noexcept {
        std::visit([&](auto work) { change(std::move(work), std::move(reply)); }, std::move(job));
    }
    void invoke(ToolFacetInvokeRequest input, ToolReplyOwner reply) const noexcept {
        auto current = generations_.find(input.generation);
        if (current == generations_.end())
            return reply->finish(
                failure("plugin", "stale_generation", "Use the current tool catalogue.", false));
        auto route = current->second.routes.find(input.alias);
        if (route == current->second.routes.end() ||
            route->second.rule.canonical != input.canonical ||
            route->second.rule.visibility != input.mode)
            return reply->finish(*invocation_failure("unknown_tool", "plugin", input.alias));
        auto id = route->second.id;
        if (installation_.extension && installation_.extension->id == id &&
            (input.alias == "read_file" || input.alias == "write_file" ||
             input.alias == "edit_file")) {
            auto args = Json::parse(input.arguments_json, nullptr, false);
            if (args.is_object() && (!args.contains("target") ||
                                     (args["target"].is_number_integer() && args["target"] == 0)))
                return builtin_.at("execution")->start(std::move(input), std::move(reply));
        }
        if (route->second.rule.restricted() && builtin_.contains(id))
            return reply->finish(*invocation_failure("approval_unavailable", id, {}));
        if (auto local = builtin_.find(id); local != builtin_.end())
            return local->second->start(std::move(input), std::move(reply));
        auto port = sessions_.find(id)->second->port();
        if (port->unavailable())
            return reply->finish(failure(
                id, "provider_unavailable",
                "Plugin attachment unavailable. Check recovery status before retrying.", false));
        port->activate([self = access_, id, port, input = std::move(input),
                        reply = std::move(reply)](int rc) mutable {
            if (rc)
                return reply->finish(
                    failure(id, "plugin_unavailable",
                            "Plugin unavailable. Inspect the installed attachment before retrying.",
                            false));
            auto current = self->generations_.find(input.generation);
            if (current == self->generations_.end())
                return reply->finish(failure(id, "stale_generation",
                                             "Check the installed plugin generation.", false));
            self->links_.prepare(
                id, self->installation_.links, current->second.installed, self->sessions_,
                [self, id, port, input = std::move(input),
                 reply = std::move(reply)](int rc) mutable {
                    if (rc)
                        return reply->finish(failure(
                            id, "peer_unavailable",
                            "A granted service is unavailable. Inspect its attachment before retrying.",
                            false));
                    self->submit(std::move(id), port, std::move(input), std::move(reply));
                });
        });
    }
    void deadline(Id generation, std::string wire, DeadlineReplyOwner reply, size_t next = 0,
                  int earliest = 0) const noexcept {
        auto current = generations_.find(generation);
        if (current == generations_.end())
            return reply->finish(-1);
        auto const& schedule = current->second.deadlines;
        if (next >= schedule.size())
            return reply->finish(earliest);
        auto const& name = schedule[next];
        auto endpoint = sessions_.at(name)->port();
        if (!endpoint->active())
            return reply->finish(-1);
        bool destinations =
            installation_.grants.at(name).spec.contract.contains("turn_destinations");
        endpoint->begin_sweep();
        links_.prepare(name, installation_.links, current->second.installed, sessions_,
                       [self = access_, endpoint, generation, next, earliest, destinations,
                        wire = std::move(wire), done = std::move(reply)](int rc) mutable {
                           if (rc || !endpoint->active()) {
                               endpoint->end_sweep();
                               return done->finish(-1);
                           }
                           auto body = destinations ? wire : std::string("[]");
                           endpoint->request<sidecar::Deadline>(
                               std::move(body), 30000,
                               [self, endpoint, generation, next, earliest, wire = std::move(wire),
                                done = std::move(done)](transport::Response result) mutable {
                                   endpoint->end_sweep();
                                   auto* value = std::get_if<sidecar::Receipt>(&result);
                                   if (!value || !value->accepted)
                                       return done->finish(-1);
                                   int delay = -1;
                                   auto end = value->body.data() + value->body.size();
                                   auto parsed = std::from_chars(value->body.data(), end, delay);
                                   if (parsed.ec != std::errc{} || parsed.ptr != end || delay < 0)
                                       return done->finish(-1);
                                   if (delay && (!earliest || delay < earliest))
                                       earliest = delay;
                                   self->deadline(generation, std::move(wire), std::move(done),
                                                  next + 1, earliest);
                               });
                       });
    }
    void start_deadline(Id generation, channel::TaskDestinations defaults,
                        DeadlineReplyOwner reply) const noexcept {
        deadline(generation, routes(defaults).dump(), std::move(reply));
    }
    void control(Id generation, std::string wire, ControlReplyOwner reply) const noexcept {
        auto it = generations_.find(generation);
        auto data = Json::parse(wire, nullptr, false);
        if (it == generations_.end() || !data.is_object() || !data.contains("owner") ||
            !data["owner"].is_string() || !data.contains("binding") ||
            !data["binding"].is_number_unsigned())
            return reply->finish({});
        auto pos = it->second.installed.find(data["owner"].get<std::string>());
        if (pos == it->second.installed.end() || pos->second != data["binding"] ||
            !sessions_.contains(pos->first) ||
            !installation_.grants.at(pos->first).spec.contract.contains("controls"))
            return reply->finish({});
        auto port = sessions_.find(pos->first)->second->port();
        port->activate([self = access_, port, id = pos->first, data = std::move(data),
                        reply = std::move(reply)](int rc) mutable {
            if (rc)
                return reply->finish({});
            std::string loan;
            if (data.contains("text_loan")) {
                auto& request = data["text_loan"];
                if (!request.is_array() || request.size() != 3 || !request[0].is_string() ||
                    !request[1].is_number_unsigned() || !request[2].is_number_unsigned() ||
                    request[1] > INT_MAX || request[2] > INT_MAX)
                    return reply->finish({});
                loan = "text:" + request[0].get<std::string>();
                auto link = self->clock_->issue();
                if (!link || !self->loans_.emplace(loan, std::pair{id, port->attachment()}).second)
                    return reply->finish({});
                if (!port->transfer(request[1].get<int>(), link) ||
                    !port->transfer(request[2].get<int>(), link)) {
                    self->loans_.erase(loan);
                    port->retire([](int status) {
                        if (status)
                            std::fputs("incomplete text transfer retirement failed\n", stderr);
                    });
                    return reply->finish({});
                }
                request = Json::array({request[0], link});
            }
            auto timeout = loan.empty() ? 30000U : 3600000U;
            port->request<sidecar::Control>(
                data.dump(), timeout,
                [self, loan = std::move(loan),
                 answer = std::move(reply)](transport::Response response) mutable {
                    if (!loan.empty())
                        self->loans_.erase(loan);
                    auto* result = std::get_if<sidecar::Receipt>(&response);
                    answer->finish(result && result->accepted ? std::move(result->body)
                                                              : std::string{});
                });
        });
    }
    void settled(std::string key, ToolFacetDeliveryAction action, Settlement reply,
                 bool ok) const noexcept {
        if (action != ToolFacetDeliveryAction::commit) {
            auto detached = adopted_.extract(key);
            if (action == ToolFacetDeliveryAction::abort && !detached.empty()) {
                // No publication took place. Retract only our exact copy, including
                // when the old attachment exited before receiving Abort.
                return snapshot_work(
                    std::move(detached.mapped()),
                    [ok, reply = std::move(reply)](snapshot_io::Completion result) mutable {
                        reply->finish(ok && written(result) ? 0 : -1);
                    });
            }
        }
        reply->finish(ok ? 0 : -1);
    }
    void settle(std::string key, ToolFacetDeliveryAction action, Settlement reply) const noexcept {
        auto sep = key.find(':');
        auto next = key.find(':', sep == key.npos ? key.size() : sep + 1);
        if (next == key.npos)
            return reply->finish(-1);
        if (key.starts_with("local:")) {
            auto entry = builtin_.find(key.substr(sep + 1, next - sep - 1));
            if (entry == builtin_.end())
                return reply->finish(-1);
            return entry->second->settle(key.substr(next + 1), action, std::move(reply));
        }
        auto record = sessions_.find(key.substr(0, sep));
        if (record == sessions_.end())
            return settled(std::move(key), action, std::move(reply), false);
        auto port = record->second->port();
        auto token = key.substr(next + 1);
        if (key.substr(sep + 1, next - sep - 1) != std::to_string(port->attachment()) ||
            !port->reserved(token))
            return settled(std::move(key), action, std::move(reply), false);
        transport::ResponsePort complete =
            [self = access_, key = std::move(key), port, action, token,
             reply = std::move(reply)](transport::Response result) mutable {
                auto* rc = std::get_if<sidecar::Receipt>(&result);
                if (rc && action != ToolFacetDeliveryAction::commit)
                    port->settle(token);
                self->settled(std::move(key), action, std::move(reply), rc && rc->accepted);
            };
        switch (action) {
        case ToolFacetDeliveryAction::commit:
            port->request<sidecar::Commit>(std::move(token), 5000, std::move(complete));
            break;
        case ToolFacetDeliveryAction::abort:
            port->request<sidecar::Abort>(std::move(token), 5000, std::move(complete));
            break;
        case ToolFacetDeliveryAction::acknowledge:
            port->request<sidecar::Acknowledge>(std::move(token), 5000, std::move(complete));
            break;
        }
    }
    void lifecycle(ToolFacetLifecycleKind kind, std::string turn,
                   std::optional<channel::UserRoute> origin,
                   channel::TaskDestinations defaults) const noexcept {
        if (kind == ToolFacetLifecycleKind::begin_turn && origin && !origin->endpoint.empty()) {
            auto display = pin(*origin);
            turns_.emplace(turn,
                           Routes{std::move(*origin), std::move(defaults), std::move(display)});
        }
        if (kind == ToolFacetLifecycleKind::interrupt_turn ||
            kind == ToolFacetLifecycleKind::end_turn)
            turns_.erase(turn);
        for (auto const& [id, device] : builtin_)
            device->lifecycle(kind, turn);
        if (kind != ToolFacetLifecycleKind::interrupt_turn)
            return;
        for (auto& [key, call] : calls_) {
            if (key.first != turn)
                continue;
            call.interrupted = true;
            if (call.card) {
                auto const& display = call.card->display;
                auto it = sessions_.find(display.session);
                if (it != sessions_.end() && it->second->attachment() == display.attachment)
                    it->second->request<sidecar::Cancel>(
                        std::to_string(call.card->serial), 2500, [](transport::Response answer) {
                            if (!std::holds_alternative<sidecar::Receipt>(answer))
                                std::fputs("approval cancellation unconfirmed\n", stderr);
                        });
            }
            if (call.serial && call.endpoint->attachment() == call.attachment)
                call.endpoint->request<sidecar::Cancel>(
                    std::to_string(call.serial), 2500, [](transport::Response reply) {
                        if (!std::holds_alternative<sidecar::Receipt>(reply))
                            std::fputs("plugin cancellation unconfirmed\n", stderr);
                    });
        }
    }
};
class Tools final : public ToolFacet {
    Bus bus_;
    ToolFacetManifest initial_;

  public:
    Tools(Bus bus, ToolFacetManifest manifest)
        : bus_(std::move(bus)), initial_(std::move(manifest)) {}
    std::variant<ToolFacetManifest, std::string> describe() noexcept override {
        return std::move(initial_);
    }
    void start(ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept override {
        if (!bus_->post([bus = bus_, request = std::move(input),
                         answer = std::move(reply)]() mutable noexcept {
                bus->invoke(std::move(request), std::move(answer));
            }))
            std::fputs("plugin call queue full\n", stderr);
    }
    void start_bindings(ToolBindingWork work, BindReply reply) noexcept override {
        if (!bus_->post(
                [bus = bus_, work = std::move(work), answer = std::move(reply)]() mutable noexcept {
                    bus->bindings(std::move(work), std::move(answer));
                }))
            std::fputs("plugin binding queue full\n", stderr);
    }
    bool lifecycle(ToolFacetLifecycleKind kind, std::string turn,
                   std::optional<channel::UserRoute> origin,
                   channel::TaskDestinations routes) noexcept override {
        return bus_->post([bus = bus_, kind, turn = std::move(turn), origin = std::move(origin),
                           routes = std::move(routes)]() mutable noexcept {
            bus->lifecycle(kind, std::move(turn), std::move(origin), std::move(routes));
        });
    }
    void start_deadline(Id generation, channel::TaskDestinations routes,
                        DeadlineReplyOwner reply) noexcept override {
        if (!bus_->post([bus = bus_, generation, routes = std::move(routes),
                         done = std::move(reply)]() mutable noexcept {
                bus->start_deadline(generation, std::move(routes), std::move(done));
            }))
            std::fputs("plugin deadline queue full\n", stderr);
    }
    void start_control(Id generation, std::string wire, ControlReplyOwner reply) noexcept override {
        if (!bus_->post([bus = bus_, gen = generation, data = std::move(wire),
                         answer = std::move(reply)]() mutable noexcept {
                bus->control(gen, std::move(data), std::move(answer));
            }))
            std::fputs("plugin control queue full\n", stderr);
    }
    bool asynchronous_delivery() const noexcept override {
        return true;
    }
    void start_delivery(std::string key, ToolFacetDeliveryAction action,
                        Settlement reply) noexcept override {
        if (!bus_->post([bus = bus_, key = std::move(key), action,
                         answer = std::move(reply)]() mutable noexcept {
                bus->settle(std::move(key), action, std::move(answer));
            }))
            std::fputs("plugin delivery queue full\n", stderr);
    }
};
class Retirement final : public ToolFacetRetirement {
    std::optional<Bus> custody_;

  public:
    explicit Retirement(Bus bus) : custody_(std::move(bus)) {}
    bool close() noexcept override {
        custody_.reset();
        return true;
    }
};
// Invoked on the existing Memory review worker. The resident loop never
// waits on the source Manager or admits a different plugin as verifier.
class ProducerProof final : public ReviewSourceOperation {
    DevicePost post_;

  public:
    explicit ProducerProof(DevicePost post) : post_(std::move(post)) {}
    ReviewSourceReceipt invoke(std::string source) noexcept override {
        using Code = memory::review_coordinator::FacetCode;
        DeviceCall call{{}, sidecar::Review::id, std::move(source)};
        call.deadline = 6500;
        if (auto receipt = lifecycle_request(post_, std::move(call))) {
            auto pair = Json::parse(*receipt, nullptr, false);
            if (pair.is_array() && pair.size() == 2 && pair[0].is_number_unsigned() &&
                pair[1].is_string() && pair[1].get_ref<std::string const&>().size() <= 256) {
                if (pair[0] == 0 && pair[1] == "")
                    return {Code::ok, {}};
                if (pair[0] == 2)
                    return {Code::refused,
                            "Memory proposal source no longer matches the producer."};
            }
        }
        return {Code::unavailable, "Memory proposal producer verification unavailable."};
    }
};
class Ports final : public LanguagePortFactory {
    LanguageRuntimeOptions runtime_;
    std::unique_ptr<Directory> directory_;
    // The physical memory image can be opened before tool declarations are
    // known, and by an offline store owner with no execution or channel port.
    std::string root_;
    std::unique_ptr<Directory> lexical_;
    std::optional<Declaration> terms_;
    bool ensure() noexcept {
        if (directory_)
            return true;
        auto dir = std::make_unique<Directory>(Installation{});
        auto result = dir->open();
        if (auto* error = std::get_if<std::string>(&result)) {
            std::fprintf(stderr, "physical device startup: %s\n", error->c_str());
            return false;
        }
        directory_ = std::move(dir);
        return true;
    }
    DevicePost device() const {
        return [bus = directory_->port()](DeviceCall call, DeviceDone reply) {
            return bus->post(
                [bus, c = std::move(call), done = std::move(reply)]() mutable noexcept {
                    bus->device(std::move(c), std::move(done));
                });
        };
    }

  public:
    explicit Ports(LanguageRuntimeOptions runtime, std::string root)
        : runtime_(std::move(runtime)), root_(std::move(root)) {}
    ToolFacetScope create_tool_facet(std::string root, ToolFacetMount mount) noexcept override {
        if (directory_)
            return {};
        auto found = discover(std::move(root), runtime_, std::move(mount));
        if (auto* error = std::get_if<std::string>(&found)) {
            std::fprintf(stderr, "plugin hub admission: %s\n", error->c_str());
            return {};
        }
        auto directory = std::make_unique<Directory>(std::get<Installation>(std::move(found)));
        auto result = directory->open();
        if (auto* error = std::get_if<std::string>(&result)) {
            std::fprintf(stderr, "plugin hub startup: %s\n", error->c_str());
            return {};
        }
        directory_ = std::move(directory);
        return {std::make_unique<Tools>(directory_->port(),
                                        std::get<ToolFacetManifest>(std::move(result))),
                std::make_unique<Retirement>(directory_->port()), directory_->take_events(),
                directory_->take_observations()};
    }
    bool retire(bool all_joined) noexcept override {
        if (!all_joined)
            return false;
        bool clean = !directory_ || directory_->close();
        return (!lexical_ || lexical_->close()) && clean;
    }
    std::function<bool(std::string)> observation_port(std::string) noexcept override {
        if (!ensure())
            return {};
        return [bus = directory_->port()](std::string wire) {
            return bus->post([bus, data = std::move(wire)]() mutable noexcept {
                bus->observe(std::move(data));
            });
        };
    }
    bool observes() const noexcept override {
        return true;
    }
    std::unique_ptr<HumanQueuePort> create(std::string module, std::string ticket,
                                           channel::CommandMenu menu,
                                           ChannelGeneration generation) noexcept override {
        if (module != "pal.channel.native_installed_provider" || !ensure())
            return {};
        return channel_port(device(), runtime_, std::move(ticket), std::move(menu),
                            std::move(generation));
    }
    bool refresh_channel_menu(ChannelGeneration generation,
                              channel::CommandMenu menu) noexcept override {
        return directory_ && channel_menu(device(), std::move(generation), std::move(menu));
    }
    ChannelRelease release_channel(std::string module,
                                   ChannelGeneration generation) noexcept override {
        if (!directory_ || module != "pal.channel.native_installed_provider")
            return ChannelRelease::unsupported;
        return channel_release(device(), std::move(generation));
    }
    ArchiveTokenizer archive_tokenizer() noexcept override {
        if (root_.empty())
            return {};
        if (!lexical_) {
            auto command = tokenizer_launch(root_, runtime_);
            if (auto* failure = std::get_if<std::string>(&command)) {
                std::fprintf(stderr, "memory tokenizer unavailable: %s\n", failure->c_str());
                return {};
            }
            auto owner = std::make_unique<Directory>(Installation{});
            if (std::holds_alternative<std::string>(owner->open()))
                return {};
            terms_.emplace(std::get<Declaration>(std::move(command)));
            lexical_ = std::move(owner);
        }
        DevicePost post = [bus = lexical_->port()](DeviceCall call, DeviceDone reply) {
            return bus->post(
                [bus, c = std::move(call), done = std::move(reply)]() mutable noexcept {
                    bus->device(std::move(c), std::move(done));
                });
        };
        // DSO ABI is synchronous on its storage worker. Resident never enters
        // Python. ASCII batches bypass this operation in search_terms.
        return [post = std::move(post), command = *terms_](std::string input) {
            auto reply = lifecycle_request(
                post, {"archive_terms", sidecar::Tokenize::id, std::move(input), command});
            if (!reply)
                std::fputs("memory tokenization receipt missing\n", stderr);
            return reply ? std::move(*reply) : std::string{};
        };
    }
    std::unique_ptr<ReviewProviderFactory> create_review(std::string module,
                                                         ReviewProviderSelection selection,
                                                         bool refresh) noexcept override {
        if (!has_native_review_image(module, selection.provider) ||
            (!root_.empty() && root_ != selection.root))
            return {};
        if (root_.empty())
            root_ = selection.root;
        auto tokens = archive_tokenizer();
        if (!tokens)
            return {};
        return mounted_review::mount(std::move(selection), refresh, std::move(tokens));
    }
    std::unique_ptr<ReviewSourceOperation>
    create_bunshin_review_source(std::string root) noexcept override {
        if (!directory_ || root != root_)
            return {};
        return std::make_unique<ProducerProof>(device());
    }
    std::unique_ptr<PluginTextPort> create_text(std::string token) noexcept override {
        if (!directory_ || token.size() != 32 ||
            token.find_first_not_of("0123456789abcdef") != token.npos)
            return {};
        return std::make_unique<TextPort>(device(), std::move(token));
    }
};
}
std::unique_ptr<LanguagePortFactory> make_sidecar_ports(LanguageRuntimeOptions runtime,
                                                        std::string root) noexcept {
    return std::make_unique<sidecar_host::Ports>(std::move(runtime), std::move(root));
}
}
