#include "../include/pal_native/stdio_line.hpp"
#include "../include/pal_native/interop/posix/open/flags.hpp"
#include "pal_native/interop/uv/thread/start.hpp"
#include "pal_native/interop/uv/handle.hpp"
#include "pal_native/read_range.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "sidecar_host.hpp"
#include "sidecar_catalogue.hpp"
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
class Tools;
class Ports;
class Directory final {
  std::unique_ptr<OwnerLoop> clock_ = std::make_unique<OwnerLoop>();
  Loop loop_ = clock_->port();
  Installation installation_;
  std::vector<std::string> mounted_;
  std::set<std::string> ordered_;
  void dependencies(std::string const* name, std::vector<std::string> const* deps) {
    if(!deps->empty()) {
      ordered_.insert(*name);
      ordered_.insert(deps->begin(), deps->end());
    }
  }
  Connections links_{loop_};
  std::map<std::string, std::unique_ptr<Session>> sessions_;
  std::map<Id, Snapshot> generations_;
  std::vector<std::unique_ptr<Session>> retired_;
  std::set<std::string> observing_;
  std::map<std::string, std::string> overflow_;
  std::string snapshot_;
  Projections views_;
  std::map<std::string, Origins> origins_;
  std::map<std::string, std::pair<std::string, Id>> loans_;
  DeviceInputs inbox_{};
  std::map<Id, unsigned> acquisitions_;
  void acquired(std::string const* key, Id attachment, Id ticket, int rc) noexcept {
    auto tally = acquisitions_.find(attachment);
    if(tally != acquisitions_.end() && !--tally->second) acquisitions_.erase(tally);
    auto it = sessions_.find(*key);
    if(it == sessions_.end() || !it->second->active() || it->second->attachment() != attachment) return;
    it->second->request<sidecar::Links>(Json{{"demand", ticket}, {"ready", !rc}}.dump(), 5000, transport::ResponsePort{[](transport::Response result) {
                                          auto* receipt = std::get_if<sidecar::Receipt>(&result);
                                          if(!receipt || !receipt->accepted) std::fputs("peer acquisition receipt unavailable\n", stderr);
                                        }});
  }
  bool admitted(Grant const* key) noexcept {
    if(generations_.empty() || !uv_is_active(interop::uv_handle(&timer_))) return false;
    auto const* members = &generations_.rbegin()->second.installed;
    auto visible = [this, members](std::string const* name) {
      if(!name->starts_with("channel:")) return members->contains(*name);
      auto session = sessions_.find(*name);
      return session != sessions_.end() &&
             read_range::any(presenters_.begin(), presenters_.end(), [name, attachment = session->second->attachment()](auto const* pin) {
               return pin->second.session == *name && pin->second.attachment == attachment;
             });
    };
    return visible(&key->provider) && visible(&key->consumer);
  }
  void listen(std::string id) {
    sessions_.at(id)->listener([self = access_, id](sidecar::Request req) {
      auto source = self->owner_->sessions_.find(id);
      if(source == self->owner_->sessions_.end() || !source->second->active() || source->second->attachment() != req.attachment) return;
      if(req.method == sidecar::PostEvent::id) {
        bool accepted = self->owner_->admit(id, req.attachment, std::exchange(req.body, {}));
        if(source->second->active()) source->second->receipt(req.serial, accepted);
        return;
      }
      auto count = ++self->owner_->acquisitions_[req.attachment];
      auto done = [self, id, attachment = req.attachment, ticket = req.serial](int rc) { self->owner_->acquired(&id, attachment, ticket, rc); };
      if(count > 8) return done(UV_EBUSY);
      Grant key{id, source->second->provider(req.body), std::exchange(req.body, {})};
      if(key.provider.starts_with("channel.")) {
        auto identity = key.provider.substr(8);
        key.provider.clear();
        for(auto it = self->owner_->presenters_.begin(); it != self->owner_->presenters_.end(); ++it) {
          auto const* pin = &it->second;
          auto pos = self->owner_->sessions_.find(pin->session);
          if(pos == self->owner_->sessions_.end() || !pos->second->active() || pos->second->identity() != identity ||
             pos->second->attachment() != pin->attachment || !pos->second->offers(key.service))
            continue;
          if(!key.provider.empty() && key.provider != pin->session) return done(UV_EBUSY);
          key.provider.assign(pin->session);
        }
      }
      auto sink = self->owner_->sessions_.find(key.provider);
      if(!self->owner_->admitted(&key) || sink == self->owner_->sessions_.end() || !sink->second->offers(key.service)) return done(UV_EACCES);
      auto server = sink->second->port();
      auto provider = key.provider;
      self->owner_->start_bound(&provider, server,
                                Notify{ff_static::bind_once(
                                    [self, attachment = req.attachment, server, done](auto key, int rc) {
                                      auto current = self->owner_->sessions_.find(key.consumer);
                                      if(rc || current == self->owner_->sessions_.end() || current->second->attachment() != attachment ||
                                         !current->second->active() || !self->owner_->admitted(&key))
                                        return done(rc ? rc : UV_ECANCELED);
                                      self->owner_->links_.pair(transfer::move(key), current->second->port(), server, Notify{done}, true);
                                    },
                                    transfer::move(key))});
    });
  }
  // Only the Directory loop touches loans and fragments. The descriptors
  // exposed to consumers never refer to a plugin process.
  struct Producer {
    std::string name;
    Id attachment;
  };
  using CardKey = std::tuple<std::string, std::string, std::string, std::string>;
  struct Loan {
    Producer owner;
    std::string token;
    std::optional<CardKey> opened{};
  };
  std::map<std::string, Loan> loans_by_claim_;
  std::map<Id, Notify> event_drains_;
  std::map<std::string, std::string> fragments_;
  std::size_t fragment_bytes_{};
  std::map<CardKey, Producer> actions_;
  EventInbox deliveries_, inputs_;

  void forget_fragments(std::string const* id) {
    auto unfinished = fragments_.extract(*id);
    if(!unfinished.empty()) fragment_bytes_ -= unfinished.mapped().size();
  }
  void revoke(std::string const* id) {
    links_.revoke(*id);
    origins_.erase(*id);
    forget_fragments(id);
    for(auto at = actions_.begin(); at != actions_.end();) {
      if(at->second.name == *id) actions_.erase(at++);
      else ++at;
    }
  }
  bool admit(std::string id, Id attachment, std::string part) {
    if(event_drains_.contains(attachment)) return false;
    auto grant = installation_.grants.find(id);
    if(grant == installation_.grants.end()) return false;
    auto const* contract = &grant->second.spec.contract;
    if(!contract->contains("post_events") || part.empty() || (part.front() != 0 && part.front() != 1) || (!part.front() && part.size() != 524289)) return false;
    auto* buffer = &fragments_[id];
    auto size = part.size() - 1;
    if(size > 32 * 1024 * 1024 - buffer->size() || size > 64 * 1024 * 1024 - fragment_bytes_) {
      forget_fragments(&id);
      return false;
    }
    buffer->append(part.data() + 1, size);
    fragment_bytes_ += size;
    if(!part.front()) return true;
    auto packet = Json::parse(*buffer, nullptr, false);
    forget_fragments(&id);
    if(packet.is_number_unsigned() && packet == static_cast<unsigned>(TaskPoll::failed)) {
      stdio::line(stderr, {"plugin task event unconfirmed: ", id});
      return true;
    }
    bool origin = (*contract)["post_events"] == "origin.v1";
    std::string part_id = "primary", summary, reference;
    if(!origin && packet.is_array() && packet.size() == 8) {
      auto* trace = &packet.back();
      if(!trace->is_array() || trace->size() != 3 || !read_range::all(trace->cbegin(), trace->cend(), [](Json const* field) {
           auto* text = field->get_ptr<std::string const*>();
           return text && text->size() <= 1024 && text->find('\0') == text->npos;
         }))
        return false;
      part_id.assign((*trace)[0].get<std::string>());
      summary.assign((*trace)[1].get<std::string>());
      reference.assign((*trace)[2].get<std::string>());
      if(part_id.empty() || (!reference.empty() && (id != installation_.role_provider || reference.starts_with("device:")))) return false;
      packet.erase(packet.end() - 1);
    }
    auto response = read_event(transfer::move(packet), false, origin ? &origins_[id] : nullptr, true);
    auto* notice = std::get_if<TaskNotice>(&response.read);
    if(!notice) {
      std::fputs("plugin task event unconfirmed\n", stderr);
      sessions_.at(id)->port()->protocol_error(attachment);
      return false;
    }
    if(loans_by_claim_.size() >= 64 ||
       read_range::any(loans_by_claim_.cbegin(), loans_by_claim_.cend(), [attachment](auto const* row) { return row->second.owner.attachment == attachment; }))
      return false;
    if(std::holds_alternative<TaskProposal>(notice->content) && id != installation_.role_provider) return false;
    auto ticket = loop_->issue();
    if(!ticket) return false;
    std::optional<CardKey> action;
    auto* payload = std::get_if<TaskContent>(&notice->content);
    auto* card = payload ? std::get_if<TaskCard>(payload) : nullptr;
    if(card) {
      auto view = Json::parse(card->projection, nullptr, false);
      if(!view.is_object() || !view.contains("interaction_id") || !view["interaction_id"].is_string()) return false;
      action.emplace(view["interaction_id"].get<std::string>(), notice->route.endpoint, notice->route.channel, notice->route.scope);
      auto old = actions_.find(*action);
      if(old != actions_.end() && old->second.attachment != attachment) return false;
      if(old == actions_.end() && actions_.size() >= 1024) return false;
    }
    if(!origin && !std::holds_alternative<TaskObservation>(notice->content)) {
      if(notice->id.size() > 1024) return false;
      bool existing = !reference.empty();
      if(existing && (!payload || !std::holds_alternative<std::string>(*payload))) return false;
      if(!existing) {
        reference.assign("device:" + Json::array({id, notice->id, part_id}).dump());
        if(payload && std::holds_alternative<std::string>(*payload)) summary.assign(std::get<std::string>(*payload));
        else if(payload && std::holds_alternative<TaskAttachment>(*payload)) {
          auto const* file = &std::get<TaskAttachment>(*payload);
          summary.assign("Attachment delivered: " + file->name + " " + file->sha256);
        } else if(summary.empty()) summary.assign("Interactive notification delivered.");
      }
      notice->receipt.emplace(notice_scope(&notice->route), background::Item{transfer::move(reference), transfer::move(summary)}, existing);
    }
    const bool resolve = card && card->mode == TaskCardMode::resolve;
    auto claim = std::to_string(ticket);
    auto token = std::exchange(notice->claim, claim);
    if(!(origin ? inputs_ : deliveries_).offer(std::exchange(*notice, {}))) return false;
    // Pin the return path before presentation. A definitive refusal
    // withdraws only the mapping acquired by this offer, never a prior card.
    Loan loan{{id, attachment}, transfer::move(token)};
    if(action) {
      if(resolve) actions_.erase(*action);
      else if(actions_.emplace(*action, Producer{id, attachment}).second) loan.opened.emplace(std::exchange(action, {}).value());
    }
    loans_by_claim_.emplace(claim, transfer::move(loan));
    return true;
  }
  port::Owner<TaskEventSource> source(bool input) noexcept {
    auto pair = transport::open_pair(SOCK_DGRAM);
    if(!std::holds_alternative<transport::Pair>(pair)) return {};
    auto sockets = std::get<transport::Pair>(transfer::move(pair));
    (input ? inputs_ : deliveries_).wake.reset(sockets.child.take());
    auto request = [self = access_, input](TaskQuery job, TaskResponsePort done) {
      return self->post<&Directory::query>(input, transfer::move(job), transfer::move(done));
    };
    auto pulse = sockets.host.take();
    return port::make<TaskEventSource, EventSource>(transfer::move(pulse), transfer::move(request));
  }
  void query(bool input, TaskQuery job, TaskResponsePort done) noexcept {
    std::optional<Producer> target;
    if(job.selection) {
      auto* pick = &*job.selection;
      auto action = actions_.find({pick->id, pick->route.endpoint, pick->route.channel, pick->route.scope});
      if(action == actions_.end()) return done({TaskPoll::advanced, TaskDecision::refused});
      target.emplace(action->second);
    } else if(!job.claim.empty()) {
      auto pending = loans_by_claim_.extract(job.claim);
      if(pending.empty()) return done({});
      if(job.disposition == TaskDisposition::refused && pending.mapped().opened) {
        auto it = actions_.find(*pending.mapped().opened);
        if(it != actions_.end() && it->second.attachment == pending.mapped().owner.attachment) actions_.erase(it);
      }
      target.emplace(std::exchange(pending.mapped().owner, {}));
      job.claim.assign(std::exchange(pending.mapped().token, {}));
    } else return done((input ? inputs_ : deliveries_).take(job.background));

    auto entry = sessions_.find(target->name);
    if(entry == sessions_.end() || !entry->second->active() || entry->second->attachment() != target->attachment) return done({});
    auto port = entry->second->port();
    port->hold();
    auto reply = [port, attachment = target->attachment, selection = bool(job.selection), done = transfer::move(done)](transport::Response result) {
      port->release();
      auto* receipt = std::get_if<sidecar::Receipt>(&result);
      if(!receipt || !receipt->accepted || !port->active() || port->attachment() != attachment) return done({});
      auto value = Json::parse(receipt->body, nullptr, false);
      if(!value.is_number_unsigned() || value < 1 || value > 3) {
        port->protocol_error(attachment);
        return done({});
      }
      done(read_event(transfer::move(value), selection, nullptr));
    };
    port->request<sidecar::Task>(event_query(transfer::move(job)).dump(), 30000, transport::ResponsePort{transfer::move(reply)});
  }
  std::map<std::string, port::Owner<BuiltinService>> builtin_;
  struct Invocation {
    Endpoint endpoint;
    Id attachment, serial;
    std::optional<PendingCard> card{};
    bool interrupted{};
    Id origin{};
    std::optional<ToolFacetInvokeRequest> original{};
  };
  using Call = std::pair<std::string, std::string>;
  std::map<Call, Invocation> calls_;
  struct Routes {
    channel::UserRoute origin;
    channel::TaskDestinations defaults;
    std::optional<Presenter> display;
  };
  std::map<std::string, Routes> turns_;
  std::map<std::string, Presenter> presenters_;
  std::optional<Presenter> pin(channel::UserRoute const* route) const noexcept {
    auto found = presenters_.find(route->endpoint);
    if(found == presenters_.end() || found->second.kind != route->channel) return {};
    return found->second;
  }
  bool live(Call const* key) const noexcept {
    auto active = calls_.find(*key);
    return active != calls_.end() && !active->second.interrupted && active->second.endpoint->active() &&
           active->second.endpoint->attachment() == active->second.attachment;
  }
  static Json route(channel::UserRoute const* r) { return Json::array({r->endpoint, r->channel, r->reply_target, r->scope}); }
  static Json routes(channel::TaskDestinations const* data) {
    auto rows = Json::array();
    for(auto r = data->routes.cbegin(); r != data->routes.cend(); ++r) rows.push_back(route(&*r));
    return rows;
  }
  uv_timer_t timer_{};
  uv_async_t shutdown_{};
  size_t remaining_{};
  size_t withdrawals_{};
  int cleanup_{};
  std::string activation_error_;
  std::set<std::string> unavailable_;
  std::optional<flux_foundry::uv_executor> executor_;
  uv_thread_t thread_{};
  bool started_{};
  // Bootstrap-only rendezvous. No invocation, receipt or reload waits here.
  std::binary_semaphore ready_{0};
  std::variant<ToolFacetManifest, std::string> initial_{std::string("plugin startup incomplete")};
  // Only this loop touches the directory. The cross-thread surface
  // accepts typed jobs, never a reference to a session or the catalogue.
  class Ingress final {
    friend Directory;
    friend Tools;
    friend Ports;
    Directory* const owner_;
    template <auto Method, class... Args> bool post(Args... args) const noexcept {
      static_assert(std::is_nothrow_invocable_r_v<void, decltype(Method), Directory*, Args...>);
      return owner_->post(ff_static::bind_once([port = owner_->access_](Args... inputs) noexcept { (port->owner_->*Method)(transfer::move(inputs)...); },
                                               transfer::move(args)...));
    }

  public:
    explicit Ingress(Directory* owner) noexcept : owner_(owner) {}
    Ingress(Ingress const&) = delete;
  } ingress_{this};
  using Bus = lease::access::shared_access<Ingress const, lease::access::shared>;
  Bus access_ = lease::access::make_ro<lease::access::shared>(std::as_const(ingress_));
  static void thread(Directory* self) noexcept { self->run(); }
  static void tick(uv_timer_t* timer) noexcept {
    auto* self = &*static_cast<Directory*>(timer->data);
    self->retired_.clear();
    for(auto it = self->sessions_.begin(); it != self->sessions_.end(); ++it) it->second->tick(self->links_.pairing(it->first));
  }
  static void drain(uv_async_t* signal) noexcept {
    auto* self = &*static_cast<Directory*>(signal->data);
    self->executor_->close();
    self->retire();
    uv_close(interop::uv_handle(signal), nullptr);
  }
  Json withdrawal(std::string const* name, Id attachment) {
    Json message{{"op", "withdraw_events"}};
    for(auto it = loans_by_claim_.cbegin(); it != loans_by_claim_.cend(); ++it) {
      if(it->second.owner.attachment != attachment || it->second.owner.name != *name) continue;
      auto withdraw = [it](EventInbox* inbox) {
        auto notice = read_range::first(inbox->ready.cbegin(), inbox->ready.cend(), [it](TaskNotice const* item) { return item->claim == it->first; });
        if(notice == inbox->ready.cend()) return false;
        inbox->ready.erase(notice);
        return true;
      };
      bool retained = withdraw(&inputs_) || withdraw(&deliveries_);
      wire_json::put(&message, "claim", it->second.token);
      wire_json::put(&message, "disposition", static_cast<unsigned>(retained ? TaskDisposition::refused : TaskDisposition::uncertain));
      loans_by_claim_.erase(it);
      break;
    }
    return message;
  }
  void close_events(std::string name, Notify done) noexcept {
    auto grant = installation_.grants.find(name);
    auto* session = sessions_.at(name).get();
    if(grant == installation_.grants.end() || !grant->second.spec.contract.contains("post_events") || !session->active()) return done(0);
    auto attachment = session->attachment();
    if(event_drains_.contains(attachment)) return done(UV_EBUSY);
    event_drains_.emplace(attachment, transfer::move(done));
    auto request = withdrawal(&name, attachment);
    session->request<sidecar::Configure>(request.dump(), 3000, transport::ResponsePort{[self = access_, name, attachment](transport::Response result) {
                                           auto pending = self->owner_->event_drains_.extract(attachment);
                                           auto* ack = std::get_if<sidecar::Receipt>(&result);
                                           if(!ack || !ack->accepted || ack->body != "withdrawn") {
                                             stdio::line(stderr, {"plugin ", name.c_str(), " event withdrawal unconfirmed"});
                                             return pending.mapped()(UV_EPROTO);
                                           }
                                           pending.mapped()(0);
                                         }});
  }
  void retire() noexcept {
    uv_timer_stop(&timer_);
    // Close admission first. Keep Portal and peer links alive until each
    // producer releases its last claim, including a crossing PostEvent.
    deliveries_.wake.reset();
    inputs_.wake.reset();
    ++withdrawals_; // A refused request may complete inline during enumeration.
    for(auto it = sessions_.begin(); it != sessions_.end(); ++it) {
      ++withdrawals_;
      close_events(it->first, Notify{[self = access_](int status) { self->owner_->withdrawn(status); }});
    }
    withdrawn(0);
  }
  void withdrawn(int status) noexcept {
    if(status) cleanup_ = status;
    if(--withdrawals_) return;
    links_.clear();
    observing_.clear();
    remaining_ = sessions_.size();
    if(!remaining_) return uv_close(interop::uv_handle(&timer_), nullptr);
    std::set<std::string> chain;
    for(auto name = mounted_.cbegin(); name != mounted_.cend(); ++name)
      if(ordered_.contains(*name) && sessions_.contains(*name)) chain.insert(*name);
    for(auto it = sessions_.begin(); it != sessions_.end(); ++it)
      if(!chain.contains(it->first)) it->second->retire(Notify{[self = access_](int rc) { self->owner_->reaped(rc); }});
    retire_dependency();
  }
  void reaped(int rc) noexcept {
    if(rc) cleanup_ = rc;
    if(!--remaining_) uv_close(interop::uv_handle(&timer_), nullptr);
  }
  void retire_dependency() noexcept {
    while(!mounted_.empty()) {
      auto name = std::exchange(mounted_.back(), {});
      mounted_.pop_back();
      if(ordered_.contains(name) && sessions_.contains(name)) {
        sessions_.at(name)->retire(Notify{[self = access_](int rc) {
          self->owner_->reaped(rc);
          self->owner_->retire_dependency();
        }});
        return;
      }
    }
  }
  void discard_view(std::string id, Id revision) noexcept {
    views_.erase({id, revision});
    auto process = sessions_.find(id);
    if(process == sessions_.end() || !process->second->active()) return;
    process->second->request<sidecar::Projection>(Json{{"release", revision}}.dump(), 5000, transport::ResponsePort{[](transport::Response response) {
                                                    auto* ack = std::get_if<sidecar::Receipt>(&response);
                                                    if(!ack || !ack->accepted) std::fputs("plugin projection release unconfirmed\n", stderr);
                                                  }});
  }
  void start_bound(std::string const* id, Endpoint endpoint, Notify done) noexcept {
    if(*id != installation_.role_provider || !installation_.model_access) return endpoint->activate(transfer::move(done));
    sessions_.at(".access")->activate(Notify{ff_static::bind_once(
        [endpoint](auto done, int rc) {
          if(rc) return done(rc);
          endpoint->activate(transfer::move(done));
        },
        transfer::move(done))});
  }
  void project(std::string id, Id revision, Notify done) noexcept {
    auto endpoint = sessions_.find(id)->second->port();
    start_bound(&id, endpoint,
                Notify{ff_static::bind_once(
                    [self = access_, endpoint, id, revision](auto done, int rc) {
                      if(rc || !self->owner_->installation_.grants.find(id)->second.spec.contract.contains("projection")) return done(rc);
                      endpoint->request<sidecar::Projection>(Json{{"revision", revision}}.dump(), 15000,
                                                             transport::ResponsePort{ff_static::bind_once(
                                                                 [self, id, revision](auto done, transport::Response result) {
                                                                   auto* receipt = std::get_if<sidecar::Receipt>(&result);
                                                                   if(!receipt || !receipt->accepted) return done(UV_EPROTO);
                                                                   auto proposal = Json::parse(receipt->body, nullptr, false);
                                                                   if(!valid_view(&proposal, id)) {
                                                                     self->owner_->discard_view(id, revision);
                                                                     return done(UV_EINVAL);
                                                                   }
                                                                   self->owner_->views_.emplace(std::pair{id, revision}, transfer::move(proposal));
                                                                   done(0);
                                                                 },
                                                                 transfer::move(done))});
                    },
                    transfer::move(done))});
  }
  void run() noexcept {
    auto* loop = &clock_->loop;
    auto failed = [this](std::string reason) {
      initial_.emplace<std::string>(transfer::move(reason));
      ready_.release();
    };
    if(uv_loop_init(loop)) return failed("plugin owner loop initialization failed");
    auto close = [this, loop] {
      uv_run(loop, UV_RUN_DEFAULT);
      executor_.reset();
      builtin_.clear();
      sessions_.clear();
      uv_run(loop, UV_RUN_DEFAULT);
      if(auto status = uv_loop_close(loop)) {
        stdio::line(stderr, {"plugin owner: uv_loop_close failed (", uv_err_name(status), ")"});
        cleanup_ = status;
      }
    };
    if(uv_timer_init(loop, &timer_)) {
      close();
      return failed("plugin owner timer unavailable");
    }
    uv_handle_set_data(interop::uv_handle(&timer_), this);
    auto reject = [this, close, failed](std::string error) {
      if(executor_) executor_->close();
      retire();
      close();
      failed(transfer::move(error));
    };
    if(uv_timer_start(&timer_, tick, 200, 200)) return reject("plugin owner timer failed");
    std::map<std::string, Id> members;
    for(auto it = installation_.grants.cbegin(); it != installation_.grants.cend(); ++it) {
      auto id = it->first;
      auto const* p = &it->second;
      if(p->physical) {
        if(p->enabled) members.emplace(id, 1);
        continue;
      }
      if(p->create) {
        if(p->enabled) builtin_.emplace(id, p->create(loop_));
      } else sessions_.emplace(id, std::make_unique<Session>(loop_, p->spec, [self = access_, id]() { self->owner_->revoke(&id); }));
      if(!p->create) listen(id);
      if(p->obsolete) {
        unavailable_.insert(id);
        stdio::line(stderr, {"plugin ", id.c_str(), " obsolete pull event contract, left detached for upgrade"});
        continue;
      }
      if(p->spec.contract.contains("projection"))
        sessions_.at(id)->published([self = access_, id] {
          std::vector<std::pair<Id, Json>> bindings;
          for(auto it = self->owner_->views_.begin(); it != self->owner_->views_.end(); ++it)
            if(it->first.first == id) bindings.emplace_back(it->first.second, it->second);
          return bindings;
        });
      dependencies(&id, &p->dependencies);
      if(!p->create && !p->spec.scoped_manifest && (!p->spec.contract.at("tools").empty() || p->spec.contract.contains("projection")) &&
         (!p->spec.contract.contains("tool_result_api") || p->spec.contract.at("tool_result_api") != 3)) {
        unavailable_.insert(id);
        stdio::line(stderr, {"plugin ", id.c_str(), " requires tool_result_api 3, left detached for repair"});
        continue;
      }
      if(p->enabled) members.emplace(id, 1);
      if(p->spec.contract.contains("observations")) observing_.insert(id);
    }
    auto notices = source(false);
    auto inputs = source(true);
    if(!notices || !inputs) return reject("device event mailbox unavailable");
    inbox_.deliveries.reset(notices.release());
    inbox_.model.reset(inputs.release());
    if(installation_.model_access) {
      sessions_.emplace(".access", std::make_unique<Session>(loop_, *installation_.model_access));
      ordered_.insert(".access");
      ordered_.insert(installation_.role_provider);
      mounted_.push_back(".access");
    }
    auto open_session = [this](std::string id) {
      ++remaining_;
      project(id, 1, Notify{[self = access_, id = std::string(id)](int code) {
                if(!code) {
                  --self->owner_->remaining_;
                  return;
                }
                auto const* definition = &self->owner_->installation_.grants.at(id);
                auto const* service = &definition->spec;
                if(!definition->entry.empty() && !service->scoped_manifest) {
                  self->owner_->unavailable_.insert(id);
                  stdio::line(stderr, {"plugin ", id.c_str(), " startup handshake failed (", uv_strerror(code), "), left detached for repair"});
                  self->owner_->sessions_.at(id)->retire(Notify{[self, id](int retired) {
                    --self->owner_->remaining_;
                    if(retired) stdio::line(stderr, {"plugin ", id.c_str(), " startup cleanup failed (", uv_strerror(retired), ")"});
                  }});
                  return;
                }
                --self->owner_->remaining_;
                if(self->owner_->activation_error_.empty()) self->owner_->activation_error_.assign("startup handshake failed for " + id);
              }});
    };
    for(auto it = sessions_.cbegin(); it != sessions_.cend(); ++it)
      if(it->second->resident() && members.contains(it->first) && !ordered_.contains(it->first)) open_session(it->first);
    // The roster is dependency-first. Only dependent residents need ordered readiness.
    for(auto c = installation_.candidates.cbegin(); c != installation_.candidates.cend(); ++c) {
      if(!members.contains(c->id)) continue;
      if(read_range::any(c->dependencies.begin(), c->dependencies.end(), [this](auto const* dep) { return unavailable_.contains(*dep); })) {
        unavailable_.insert(c->id);
        stdio::line(stderr, {"plugin ", c->id.c_str(), " suspended because a dependency failed at startup"});
        continue;
      }
      mounted_.push_back(c->id);
      auto entry = sessions_.find(c->id);
      if(ordered_.contains(c->id) && entry != sessions_.end() && entry->second->resident()) {
        open_session(c->id);
        while(remaining_) uv_run(loop, UV_RUN_ONCE);
        if(!activation_error_.empty()) break;
      }
    }
    while(remaining_) uv_run(loop, UV_RUN_ONCE);
    if(!activation_error_.empty()) return reject(std::exchange(activation_error_, {}));
    for(auto id = unavailable_.cbegin(); id != unavailable_.cend(); ++id) {
      members.erase(*id);
      observing_.erase(*id);
      std::erase(mounted_, *id);
    }
    for(auto grant = installation_.grants.begin(); grant != installation_.grants.end(); ++grant) {
      auto* spec = &grant->second.spec;
      if(spec->scoped_manifest) wire_json::replace(&spec->contract, sessions_.at(grant->first)->admitted());
    }
    auto compiled = compile(&installation_, transfer::move(members), 1, &views_);
    if(std::holds_alternative<std::string>(compiled)) return reject(std::get<std::string>(transfer::move(compiled)));
    auto initial = std::get<Publication>(transfer::move(compiled));
    generations_.emplace(1, std::exchange(initial.snapshot, {}));
    executor_.emplace(std::nothrow, loop, 256, 32);
    if(executor_->error()) return reject("plugin owner executor unavailable");
    if(uv_async_init(loop, &shutdown_, drain)) return reject("plugin owner shutdown unavailable");
    uv_handle_set_data(interop::uv_handle(&shutdown_), this);
    initial.manifest.unavailable_on_start.assign(unavailable_.begin(), unavailable_.end());
    unavailable_.clear();
    initial_.emplace<ToolFacetManifest>(transfer::move(initial).manifest);
    ready_.release();
    close();
  }
  void present(Call key, std::string intent, std::string prompt, std::optional<double> deadline, Decide done) noexcept {
    auto turn = turns_.find(key.first);
    if(!live(&key)) return done(Consent::cancelled);
    if(turn == turns_.end() || !turn->second.display || prompt.size() > 65536 || prompt.find('\0') != prompt.npos) return done(Consent::unavailable);
    auto display = *turn->second.display;
    auto owner = sessions_.find(display.session);
    if(owner == sessions_.end() || !display.matches(pin(&turn->second.origin)) || owner->second->attachment() != display.attachment)
      return done(Consent::cancelled);
    auto target = route(&turn->second.origin);
    auto operation = Json::array({display.ticket, display.attachment, transfer::move(intent), target}).dump();
    auto permit = std::make_unique<execution::Approval>(operation);
    auto issued = permit->issue(prompt, deadline);
    if(issued != execution::Approval::Issue::ready) return done(issued == execution::Approval::Issue::expired ? Consent::expired : Consent::unavailable);
    auto card = Json{{"op", "present"},
                     {"ticket", display.ticket},
                     {"identity", permit->identity()},
                     {"text", prompt},
                     {"expires", deadline ? Json(permit->expires_at()) : Json(nullptr)},
                     {"route", transfer::move(target)}}
                    .dump();
    auto timeout = deadline ? transport::Deadline{static_cast<Id>(permit->remaining() * 1000) + 3000} : std::nullopt;
    auto serial = owner->second->request<sidecar::Decision>(
        transfer::move(card), timeout,
        transport::ResponsePort{ff_static::bind_once(
            [self = access_, display, key, permit = transfer::move(permit)](auto operation, auto prompt, auto done, transport::Response response) {
              auto call = self->owner_->calls_.find(key);
              if(call != self->owner_->calls_.end()) call->second.card.reset();
              auto turn = self->owner_->turns_.find(key.first);
              auto result = self->owner_->live(&key) && turn != self->owner_->turns_.end() && display.matches(self->owner_->pin(&turn->second.origin))
                                ? decision_body(permit->identity(), transfer::move(response))
                                : Consent::cancelled;
              done(permit->settle(permit->identity(), transfer::move(operation), transfer::move(prompt), result));
            },
            transfer::move(operation), transfer::move(prompt), transfer::move(done))});
    if(serial) calls_.at(key).card.emplace(transfer::move(display), serial);
  }
  using DiskResult = flux_foundry::result_t<snapshot_io::Completion, snapshot_io::FlowFailure>;
  std::map<Id, Once<snapshot_io::Completion>> disk_;
  std::map<std::string, snapshot_io::RetractBatch> adopted_;
  struct DiskReceiver {
    using value_type = DiskResult;
    Bus owner;
    Id ticket;
    void emplace(DiskResult result) noexcept {
      auto joined = owner->owner_->disk_.extract(ticket);
      if(!joined.empty())
        joined.mapped()(result.has_value() ? transfer::move(result).value() : snapshot_io::Completion{snapshot_io::WorkExtent::not_submitted, UV_ENOMEM});
    }
  };
  void snapshot_work(snapshot_io::Operation operation, Once<snapshot_io::Completion> done) noexcept {
    using namespace snapshot_io;
    static const auto blueprint = flux_foundry::make_blueprint<Job, FlowFailure>() | ff_static::await_inline<FileAwaitable>() | flux_foundry::end();
    auto ticket = loop_->issue();
    if(!ticket) return done({WorkExtent::not_submitted, UV_EOVERFLOW});
    disk_.emplace(ticket, transfer::move(done));
    auto receiver = DiskReceiver{access_, ticket};
    auto runner = flux_foundry::make_runner_view(blueprint, receiver);
    if(!runner(Job{&clock_->loop, transfer::move(operation)})) receiver.emplace(flux_foundry::error_t<FlowFailure>{FlowFailure{FlowFailure::Kind::allocation}});
  }
  static bool written(snapshot_io::Completion const* result) noexcept {
    return result->extent == snapshot_io::WorkExtent::completed && !result->backend_status && result->failure.ok();
  }
  void finish_invocation(Call key, std::string id, Endpoint port, ToolReplyOwner done, transport::Response result) noexcept {
    if(origins_.contains(id)) {
      if(auto* receipt = std::get_if<sidecar::Receipt>(&result); receipt && receipt->accepted) {
        auto value = Json::parse(receipt->body, nullptr, false);
        if(value.is_object() && value.contains("detail")) origins_.at(id).release(&value["detail"]);
      }
    }
    auto call = calls_.extract(key);
    if(auto* failure = std::get_if<transport::Trouble>(&result); failure && !failure->submitted && !call.empty() && !call.mapped().serial)
      if(call.mapped().origin && origins_.contains(id)) origins_.at(id).values.erase(call.mapped().origin);
    port->release();
    if(auto* receipt = std::get_if<sidecar::Receipt>(&result); receipt && receipt->accepted && receipt->body == "original.v1") {
      // Consume the one-shot call, never arguments or an alias supplied by the reply.
      auto const* grant = &installation_.grants.at(id).replacement;
      if(!call.empty() && call.mapped().origin && origins_.contains(id)) origins_.at(id).values.erase(call.mapped().origin);
      if(!*grant || call.empty() || !call.mapped().original || !port->active() || port->attachment() != call.mapped().attachment ||
         !generations_.contains(call.mapped().original->generation) || call.mapped().interrupted || !builtin_.contains((*grant)->base))
        return done->finish(failure(id, "invalid_delegation", "No active grant for this call. Check provider state before retrying.", true));
      return builtin_.at((*grant)->base)->start(std::exchange(call.mapped().original, {}).value(), transfer::move(done));
    }
    auto decoded = decode(id, port, transfer::move(result));
    if(auto* invalid = std::get_if<RejectedDelivery>(&decoded)) {
      auto token = std::exchange(invalid->token, {});
      return (void)port->request<sidecar::Abort>(
          token, 5000,
          transport::ResponsePort{ff_static::bind_once(
              [id = transfer::move(id)](auto reservation, auto done, auto result) {
                reservation.release();
                auto* ack = std::get_if<sidecar::Receipt>(&result);
                if(ack && ack->accepted) {
                  return done->finish(failure(id, "invalid_plugin_reply", "Invalid plugin receipt. Verify the effect before retrying.", true));
                }
                done->finish(
                    failure(id, "plugin_abort_unconfirmed", "Invalid plugin receipt. Cleanup was not confirmed. Inspect plugin state before retrying.", true));
              },
              softusb::Reservation{port, token}, transfer::move(done))});
    }
    auto reply = std::get<ToolFacetInvokeReply>(transfer::move(decoded));
    if(!reply.transport_ok || !reply.delivery_token || reply.captures.empty()) return done->finish(transfer::move(reply));
    snapshot_io::AdoptBatch job{installation_.root, transfer::move(id), {}};
    for(auto c = reply.captures.cbegin(); c != reply.captures.cend(); ++c) job.expected.push_back({c->id, {}, c->digest, c->bytes, key.second, c->coverage});
    snapshot_work(transfer::move(job),
                  Once<snapshot_io::Completion>{ff_static::bind_once(
                      [self = access_](auto reply, auto done, snapshot_io::Completion result) {
                        auto success = written(&result) && bool(result.adopted);
                        if(result.adopted) self->owner_->adopted_.emplace(*reply.delivery_token, std::exchange(result.adopted, {}).value());
                        if(!success) {
                          reply.transport_ok = false;
                          reply.diagnostic.assign("private snapshot transfer failed at stage " + std::to_string(int(result.failure.stage)) + " (code " +
                                                  std::to_string(int(result.failure.code)) + ", io " +
                                                  std::to_string(result.backend_status ? result.backend_status : result.failure.system_error) + ", cleanup " +
                                                  std::to_string(result.failure.cleanup_error) + ")");
                        }
                        done->finish(transfer::move(reply));
                      },
                      transfer::move(reply), transfer::move(done))});
  }
  void deny(Call key, std::string id, ToolReplyOwner done, Consent result) noexcept {
    auto call = calls_.extract(key);
    if(!call.empty()) {
      if(!call.mapped().serial)
        if(call.mapped().origin && origins_.contains(id)) origins_.at(id).values.erase(call.mapped().origin);
      call.mapped().endpoint->release();
    }
    done->finish(*invocation_failure("approval_" + std::string(decision_text(result)), transfer::move(id), {}));
  }
  void resume(Call key, std::string id, Endpoint endpoint, ToolReplyOwner done, Id serial, Consent answer) noexcept {
    if(!live(&key)) return deny(key, transfer::move(id), transfer::move(done), Consent::cancelled);
    if(auto it = calls_.find(key); it != calls_.end()) it->second.original.reset();
    auto payload = Json{{"op", "resume"}, {"serial", serial}, {"decision", decision_text(answer)}}.dump();
    endpoint->request<sidecar::Decision>(transfer::move(payload), std::nullopt,
                                         transport::ResponsePort{ff_static::bind_once(
                                             [self = access_, endpoint](auto key, auto id, auto done, transport::Response result) {
                                               self->owner_->finish_invocation(transfer::move(key), transfer::move(id), endpoint, transfer::move(done),
                                                                               transfer::move(result));
                                             },
                                             key, transfer::move(id), transfer::move(done))});
  }
  void dispatch(Call key, std::string id, Endpoint endpoint, std::string body, bool delegated, ToolReplyOwner done) noexcept {
    if(!live(&key)) return deny(key, transfer::move(id), transfer::move(done), Consent::cancelled);
    auto binding = delegated ? std::to_string(endpoint->attachment()) + ":" + body : std::string{};
    // Invoke and post-approval resume await tool completion. Only the provider
    // knows its execution budget. Cancellation travels on its own serial.
    auto serial = endpoint->request<sidecar::Invoke>(
        transfer::move(body), std::nullopt,
        transport::ResponsePort{ff_static::bind_once(
            [self = access_, endpoint](auto key, auto id, auto done, auto binding, transport::Response result) {
              auto* receipt = std::get_if<sidecar::Receipt>(&result);
              if(!binding.empty() && receipt && !receipt->accepted && receipt->body.starts_with("approval:")) {
                auto request = Json::parse(receipt->body.substr(9), nullptr, false);
                auto resume = ff_static::bind_once(
                    [self, key, endpoint, serial = receipt->serial](auto id, auto done, Consent answer) {
                      self->owner_->resume(key, transfer::move(id), endpoint, transfer::move(done), serial, answer);
                    },
                    transfer::move(id), transfer::move(done));
                if(!request.is_array() || request.size() != 2 || !request[0].is_string() || (!request[1].is_number() && !request[1].is_null()))
                  return resume(Consent::unavailable);
                return self->owner_->present(key, transfer::move(binding), request[0].get<std::string>(),
                                             request[1].is_null() ? std::nullopt : std::optional{request[1].get<double>()}, Decide{transfer::move(resume)});
              }
              self->owner_->finish_invocation(transfer::move(key), transfer::move(id), endpoint, transfer::move(done), transfer::move(result));
            },
            key, transfer::move(id), transfer::move(done), transfer::move(binding))});
    if(serial) {
      auto at = calls_.find(key);
      if(at != calls_.end()) at->second.serial = serial;
    }
  }
  void authorize(Call key, std::string id, Endpoint endpoint, Json body, execution::admission::Rule rule, ToolReplyOwner done, bool allowed) noexcept {
    using Action = execution::admission::Decision;
    using Mode = execution::admission::Consent;
    auto choice = rule.decide(rule.plugin_policy,
                              rule.consent == Mode::required     ? "required"
                              : rule.consent == Mode::on_request ? "on_request"
                                                                 : "none",
                              allowed);
    if(choice == Action::deny) return deny(key, transfer::move(id), transfer::move(done), Consent::denied);
    if(choice != Action::prompt) return dispatch(key, transfer::move(id), endpoint, body.dump(), choice == Action::delegate, transfer::move(done));
    auto prompt = "Allow " + body["alias"].get<std::string>() + " once?\n" + body["arguments"].dump(-1, ' ', true);
    auto binding = std::to_string(endpoint->attachment()) + ":" + body.dump();
    present(key, transfer::move(binding), transfer::move(prompt), std::nullopt,
            Decide{ff_static::bind_once(
                [self = access_, key, endpoint, body = transfer::move(body)](auto id, auto done, Consent answer) {
                  if(answer != Consent::approved) return self->owner_->deny(key, transfer::move(id), transfer::move(done), answer);
                  self->owner_->dispatch(key, transfer::move(id), endpoint, body.dump(), false, transfer::move(done));
                },
                transfer::move(id), transfer::move(done))});
  }
  void submit(std::string id, Endpoint endpoint, ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept {
    auto args = Json::parse(input.arguments_json, nullptr, false);
    if(!args.is_object()) return reply->finish(*invocation_failure("invalid_arguments", id, "Arguments must be a JSON object."));
    auto key = Call{input.turn_id, input.call_id};
    Json body = {{"alias", input.alias},       {"canonical", input.canonical}, {"arguments", transfer::move(args)},
                 {"mode", input.mode},         {"turn", input.turn_id},        {"call", input.call_id},
                 {"round", input.round_index}, {"index", input.call_index},    {"count", input.batch_size}};
    auto generation = generations_.find(input.generation);
    if(generation == generations_.end() || !generation->second.installed.contains(id))
      return reply->finish(failure(id, "stale_generation", "Inspect the current plugin catalogue.", false));
    wire_json::put(&body, "revision", generation->second.installed.find(id)->second);
    auto const* declaration = &installation_.grants.find(id)->second.spec.contract;
    if(declaration->contains("consumes")) {
      Json peers = Json::object(), revisions = Json::object();
      for(auto grant = installation_.links.cbegin(); grant != installation_.links.cend(); ++grant) {
        auto source = generation->second.installed.find(grant->provider);
        if(grant->consumer != id || source == generation->second.installed.end()) continue;
        peers[grant->service].push_back(grant->provider);
        wire_json::put(&revisions, grant->provider, source->second);
      }
      wire_json::put(&body, "peers", transfer::move(peers));
      wire_json::put(&body, "peer_revisions", transfer::move(revisions));
    }
    if(auto turn = turns_.find(input.turn_id); turn != turns_.end() && id == installation_.role_provider)
      wire_json::put(&body, "source_channel", turn->second.origin.endpoint);
    if(auto turn = turns_.find(input.turn_id);
       turn != turns_.end() && declaration->contains("turn_destinations") &&
       std::ranges::find((*declaration)["turn_destinations"], Json(input.alias)) != (*declaration)["turn_destinations"].end()) {
      wire_json::put(&body, "destinations", Json::array({route(&turn->second.origin), routes(&turn->second.defaults)}));
    }
    if(input.transform) wire_json::put(&body, "transform", {{"ok", input.transform->completed}, {"text", std::exchange(input.transform->text, {})}});
    auto [at, added] = calls_.emplace(key, Invocation{endpoint, endpoint->attachment(), 0});
    if(!added) return reply->finish(failure(id, "duplicate_invocation", "Call already in progress. Inspect its status before retrying.", true));
    if(auto turn = turns_.find(input.turn_id); turn != turns_.end() && declaration->contains("post_events") && (*declaration)["post_events"] == "origin.v1") {
      auto token = loop_->issue();
      if(!token || origins_[id].values.size() >= 4096) {
        calls_.erase(key);
        return reply->finish(failure(id, "observation_limit", "Finish active background sessions and retry.", false));
      }
      at->second.origin = token;
      origins_[id].values.emplace(token, turn->second.origin);
      wire_json::put(&body, "origin", token);
    }
    endpoint->hold();
    auto rule = generation->second.routes.at(input.alias).rule;
    auto const* grant = &installation_.grants.at(id).replacement;
    if(*grant && (*grant)->delegates.contains(input.alias) && !input.transform) at->second.original.emplace(transfer::move(input));
    if(!rule.plugin_policy) return authorize(key, transfer::move(id), endpoint, transfer::move(body), transfer::move(rule), transfer::move(reply), true);
    auto request = Json{{"op", "policy"}, {"call", body}}.dump();
    struct PolicyReply {
      Bus self;
      Call key;
      Endpoint endpoint;
      std::string id;
      Json body;
      execution::admission::Rule rule;
      ToolReplyOwner done;
      void operator()(transport::Response result) noexcept {
        auto* answer = std::get_if<sidecar::Receipt>(&result);
        self->owner_->authorize(std::exchange(key, {}), std::exchange(id, {}), endpoint, std::exchange(body, Json{}), std::exchange(rule, {}),
                                std::exchange(done, {}), answer && answer->accepted && answer->body == "true");
      }
    };
    endpoint->request<sidecar::Decision>(
        transfer::move(request), 5000,
        transport::ResponsePort{PolicyReply{access_, key, endpoint, transfer::move(id), transfer::move(body), transfer::move(rule), transfer::move(reply)}});
  }
  void publish(Compiled compiled, BindReply reply, std::string changed) noexcept {
    if(std::holds_alternative<std::string>(compiled)) return reply->finish(std::get<std::string>(transfer::move(compiled)));
    auto publication = std::get<Publication>(transfer::move(compiled));
    auto attaching = publication.snapshot.installed.contains(changed);
    if(!generations_.emplace(publication.manifest.generation, std::exchange(publication.snapshot, {})).second)
      return reply->finish(std::string("duplicate tool generation"));
    if(installation_.grants.at(changed).physical) return reply->finish(transfer::move(publication).manifest);
    if(attaching) {
      if(std::ranges::find(mounted_, changed) == mounted_.end()) mounted_.push_back(changed);
      if(installation_.grants.at(changed).spec.contract.contains("observations")) observing_.insert(changed);
    } else {
      std::erase(mounted_, changed);
      observing_.erase(changed);
    }
    reply->finish(transfer::move(publication).manifest);
  }
  std::string provider(std::string_view entry) const {
    for(auto it = installation_.grants.cbegin(); it != installation_.grants.cend(); ++it)
      if(it->second.entry == entry) return it->first;
    return {};
  }
  Compiled projected(Members members, Id revision) const noexcept { return compile(&installation_, transfer::move(members), revision, &views_); }
  void change(ToolBindingChange request, BindReply reply) noexcept {
    auto channel = request.provider.starts_with("channel:");
    auto id = channel ? request.provider.substr(8) : provider(request.provider);
    auto current = generations_.find(request.base);
    constexpr std::string_view prefix = "pal.plugins_builtin.", suffix = ".native_tools";
    auto fresh = id.empty() && request.attach && request.discovered && request.provider.starts_with(prefix) && request.provider.ends_with(suffix) &&
                 request.provider.size() > prefix.size() + suffix.size();
    if(fresh) id.assign(request.provider.substr(prefix.size(), request.provider.size() - prefix.size() - suffix.size()));
    if(id.empty() || current == generations_.end() || request.generation <= request.base || generations_.contains(request.generation))
      return reply->finish(std::string("unknown plugin or stale generation"));
    auto members = current->second.installed;
    if(channel) {
      auto p = installation_.grants.find(id);
      if(p == installation_.grants.end() || !p->second.physical) return reply->finish(std::string("missing channel tool grant"));
      if(request.attach) members.insert_or_assign(id, request.generation);
      else members.erase(id);
      return publish(projected(transfer::move(members), request.generation), transfer::move(reply), id);
    }

    if(request.attach && !members.contains(id) && (fresh || !installation_.grants.at(id).create)) {
      auto entry = std::ranges::find(installation_.candidates, id, &ToolServiceProviders::Candidate::id);
      if(fresh && (entry != installation_.candidates.end() || installation_.grants.contains(id))) return reply->finish(std::string("occupied plugin identity"));
      if(!fresh && entry == installation_.candidates.end()) return reply->finish(std::string("missing installed plugin"));
      auto facts = fresh
                       ? ToolServiceProviders::Candidate{id, request.discovered->version, true, request.discovered->dependencies, request.discovered->controls}
                       : *entry;
      for(auto name = facts.dependencies.cbegin(); name != facts.dependencies.cend(); ++name)
        if(!members.contains(*name)) return reply->finish(std::string("missing plugin dependency: ") + *name);
      auto plan = recheck(&installation_, &facts, fresh);
      if(std::holds_alternative<std::string>(plan)) return reply->finish(std::get<std::string>(transfer::move(plan)));
      auto definition = std::get<Provider>(transfer::move(plan));
      if(fresh) {
        installation_.discovered.insert(id);
        dependencies(&id, &facts.dependencies);
        sessions_.emplace(id, std::make_unique<Session>(loop_, definition.spec, [self = access_, id] { self->owner_->revoke(&id); }));
        listen(id);
      } else if(!sessions_.at(id)->replace(definition.spec)) return reply->finish(std::string("plugin still retiring"));
      installation_.grants.insert_or_assign(id, transfer::move(definition));
      if(fresh) installation_.candidates.push_back(transfer::move(facts));
    }
    if(request.attach) members.insert_or_assign(id, request.generation);
    else members.erase(id);
    auto const* definition = &installation_.grants.find(id)->second;
    if(request.attach && definition->spec.contract.contains("projection")) {
      project(id, request.generation,
              Notify{ff_static::bind_once(
                  [self = access_, id, revision = request.generation](auto members, auto reply, int rc) {
                    if(rc) return reply->finish(std::string("plugin projection refused: ") + uv_strerror(rc));
                    auto prepared = self->owner_->projected(transfer::move(members), revision);
                    if(std::holds_alternative<std::string>(prepared)) self->owner_->discard_view(id, revision);
                    self->owner_->publish(transfer::move(prepared), transfer::move(reply), id);
                  },
                  transfer::move(members), transfer::move(reply))});
      return;
    }
    auto candidate = compile(&installation_, transfer::move(members), request.generation, &views_, id);
    if(definition->create) {
      if(request.attach && !builtin_.contains(id) && std::holds_alternative<Publication>(candidate)) builtin_.emplace(id, definition->create(loop_));
      return publish(transfer::move(candidate), transfer::move(reply), id);
    }
    auto* process = &sessions_.find(id)->second;
    if(!request.attach || !(*process)->resident() || std::holds_alternative<std::string>(candidate))
      return publish(transfer::move(candidate), transfer::move(reply), id);
    start_bound(&id, (*process)->port(),
                Notify{ff_static::bind_once(
                    [self = access_, id](auto proposal, auto answer, int rc) {
                      if(rc) return answer->finish(std::string("plugin activation failed: ") + uv_strerror(rc));
                      self->owner_->publish(transfer::move(proposal), transfer::move(answer), id);
                    },
                    transfer::move(candidate), transfer::move(reply))});
  }
  void change(ToolBindingProbe request, BindReply reply) noexcept {
    auto id = provider(request.provider);
    auto current = generations_.find(request.generation);
    if(id.empty() || current == generations_.end() || !current->second.installed.contains(id))
      return reply->finish(std::string("idle probe generation unavailable"));
    if(auto local = builtin_.find(id); local != builtin_.end()) return reply->finish(ToolBindingIdle{request.generation, local->second->idle()});
    sessions_.find(id)->second->probe(Notify{[gen = request.generation, answer = transfer::move(reply)](int rc) {
      if(rc && rc != UV_EBUSY) return answer->finish(std::string("plugin idle probe failed"));
      answer->finish(ToolBindingIdle{gen, !rc});
    }});
  }
  void release_session(std::string id, Id gen, BindReply reply, int withdrawal_status) noexcept {
    links_.revoke(id);
    sessions_.at(id)->retire(Notify{ff_static::bind_once(
        [self = access_, id, gen, withdrawal_status](auto answer, int rc) {
          auto finish = [id, rc, gen, withdrawal_status, answer = transfer::move(answer)](int cleanup) {
            auto status = withdrawal_status ? withdrawal_status : rc ? rc : cleanup;
            if(status) return answer->finish(std::string("plugin cleanup failed for ") + id + ": " + uv_strerror(status));
            answer->finish(ToolBindingReleased{gen});
          };
          if(id == self->owner_->installation_.role_provider && self->owner_->installation_.model_access)
            self->owner_->sessions_.at(".access")->retire(Notify{transfer::move(finish)});
          else finish(0);
        },
        transfer::move(reply))});
  }
  void change(ToolBindingRelease request, BindReply reply) noexcept {
    auto past = generations_.find(request.generation);
    if(past == generations_.end() || generations_.size() < 2) return reply->finish(std::string("tool generation not held"));
    auto old = std::exchange(past->second.installed, {});
    generations_.erase(past);
    // Each generation change affects a single plugin. Dependency changes
    // are individual generation changes ordered by the existing Hub batch.
    for(auto item = old.cbegin(); item != old.cend(); ++item) {
      auto id = item->first;
      auto rev = item->second;
      bool current = false, referenced = false;
      for(auto generation = generations_.begin(); generation != generations_.end(); ++generation) {
        auto entry = generation->second.installed.find(id);
        if(entry == generation->second.installed.end()) continue;
        current = true;
        if(entry->second == rev) {
          referenced = true;
          break;
        }
      }
      if(!referenced && views_.contains({id, rev})) {
        if(current) discard_view(id, rev);
        else views_.erase({id, rev});
      }
      if(current || installation_.grants.at(id).physical) continue;
      if(builtin_.erase(id)) continue;
      // A producer can become ready just after the idle probe. Stop its
      // outlet while the retiring generation can still answer on Portal.
      return close_events(id,
                          Notify{ff_static::bind_once([self = access_, id, gen = request.generation](
                                                          auto answer, int status) { self->owner_->release_session(id, gen, transfer::move(answer), status); },
                                                      transfer::move(reply))});
    }
    reply->finish(ToolBindingReleased{request.generation});
  }

public:
  explicit Directory(Installation installation) : installation_(transfer::move(installation)) {}
  ~Directory() {
    if(started_ && !close()) std::fputs("plugin host cleanup failed\n", stderr);
  }
  std::variant<ToolFacetManifest, std::string> open() noexcept {
    if(interop::start_thread<Directory, thread>(&thread_, this)) return std::string("failed to start plugin owner");
    started_ = true;
    ready_.acquire();
    if(std::holds_alternative<std::string>(initial_)) {
      if(uv_thread_join(&thread_)) std::fputs("plugin owner startup join failed\n", stderr);
      started_ = false;
    }
    return std::exchange(initial_, {});
  }
  bool close() noexcept {
    if(!started_) return !cleanup_;
    if(uv_async_send(&shutdown_) || uv_thread_join(&thread_)) return false;
    started_ = false;
    return !cleanup_;
  }
  auto port() const noexcept { return access_; }
  auto take_inbox() noexcept { return std::exchange(inbox_, {}); }
  template <class F> bool post(F job) noexcept {
    flux_foundry::task_wrapper_sbo task{transfer::move(job)};
    return executor_ && executor_->try_dispatch_batch(&task, 1) == 1;
  }
  void remove_presenters(std::string_view key, std::optional<std::string_view> ticket) {
    for(auto it = presenters_.begin(); it != presenters_.end();) {
      if(it->second.session != key || (ticket && it->second.ticket != *ticket)) ++it;
      else presenters_.erase(it++);
    }
  }
  void device(DeviceCall call, DeviceDone done) noexcept {
    if(call.method == sidecar::Review::id) {
      if(!call.key.empty() || installation_.role_provider.empty() || std::ranges::find(mounted_, installation_.role_provider) == mounted_.end())
        return done({});
      call.key.assign(installation_.role_provider);
    }
    if(call.method == sidecar::Text::id) {
      auto it = loans_.find(call.key);
      if(it == loans_.end()) return done({});
      auto attached = sessions_.find(it->second.first);
      if(attached == sessions_.end() || attached->second->attachment() != it->second.second) return done({});
      call.key.assign(it->second.first);
    }
    auto entry = sessions_.find(call.key);
    if(call.launch) {
      if(call.key.starts_with("channel:")) {
        auto p = installation_.grants.find(call.launch->id);
        // An open stream cannot silently acquire a different set of tools.
        auto declared = p != installation_.grants.end() && p->second.physical;
        if(declared ? p->second.spec.contract != call.launch->contract : !call.launch->contract.at("tools").empty()) return done({});
      }
      if(entry == sessions_.end()) {
        if(!call.launch->policy.idle_timeout_seconds || (call.launch->policy.residency != launch::Residency::resident && call.method != sidecar::Tokenize::id))
          return done({});
        auto observes = call.launch->contract.contains("observations");
        sessions_.emplace(call.key, std::make_unique<Session>(loop_, std::exchange(call.launch, {}).value(),
                                                              [self = access_, id = call.key] { self->owner_->links_.revoke(id); }));
        listen(call.key);
        if(observes) observing_.insert(call.key);
      }
      call.launch.reset();
      auto port = sessions_.at(call.key)->port();
      port->activate(Notify{ff_static::bind_once(
          [self = access_, port](auto call, auto done, int rc) {
            if(rc) return done({});
            if(!self->owner_->snapshot_.empty() && self->owner_->observing_.contains(call.key)) self->owner_->event(&call.key, port, self->owner_->snapshot_);
            self->owner_->device(transfer::move(call), transfer::move(done));
          },
          transfer::move(call), transfer::move(done))});
      return;
    }
    if(entry == sessions_.end()) return done({});
    auto port = entry->second->port();
    if(!call.method) {
      auto key = std::exchange(call.key, {});
      observing_.erase(key);
      remove_presenters(key, {});
      overflow_.erase(key);
      links_.revoke(key);
      if(call.message == "isolate" || call.message == "fault_join") {
        entry->second->isolate();
        if(call.message == "isolate") return done("0");
      }
      port->retire(Notify{ff_static::bind_once(
          [self = access_, key](auto done, int rc) {
            auto it = self->owner_->sessions_.find(key);
            if(it == self->owner_->sessions_.end()) return done({});
            self->owner_->retired_.push_back(std::exchange(it->second, {}));
            self->owner_->sessions_.erase(it);
            done(rc ? Reply{} : Reply{"0"});
          },
          transfer::move(done))});
      return;
    }
    if(!port->active() || (call.stream && !port->transfer(*call.stream, call.link)) || (call.echo && !port->transfer(*call.echo, call.link))) return done({});
    std::optional<Presenter> display;
    if(call.method == sidecar::Configure::id && call.key.starts_with("channel:")) {
      auto data = Json::parse(call.message, nullptr, false);
      if(data.is_object() && data.contains("ticket") && data.contains("op")) {
        auto ticket = data["ticket"].get<std::string>();
        if(data["op"] == "fence" && data.value("pause", false) && port->in_use()) return done("1");
        if(data["op"] == "open") display.emplace(call.key, ticket, data["endpoint"].get<std::string>(), data["kind"].get<std::string>(), port->attachment());
        if(data["op"] == "close") {
          remove_presenters(call.key, ticket);
          if(!read_range::any(presenters_.begin(), presenters_.end(), [key = std::string_view(call.key)](auto const* e) { return e->second.session == key; }))
            links_.revoke(call.key);
        }
      }
    }
    auto finish = ff_static::bind_once(
        [self = access_, display = transfer::move(display)](auto done, transport::Response response) {
          auto* value = std::get_if<sidecar::Receipt>(&response);
          if(!value) return done(std::get<transport::Trouble>(response));
          if(!value->accepted) return done(Declined{std::get<sidecar::Receipt>(transfer::move(response))});
          if(display) self->owner_->presenters_.insert_or_assign(display->endpoint, *display);
          done(std::exchange(value->body, {}));
        },
        transfer::move(done));
    switch(call.method) {
#define DEVICE_METHOD(M)                                                                                                                                       \
  case sidecar::M::id:                                                                                                                                         \
    port->request<sidecar::M>(std::exchange(call.message, {}), call.deadline, transport::ResponsePort{transfer::move(finish)});                                \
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
  void event(std::string const* id, Endpoint port, std::string wire) noexcept {
    if(!port->active()) return;
    if(port->pending_requests() >= 16) {
      overflow_.insert_or_assign(*id, snapshot_);
      return;
    }
    port->request<sidecar::Observation>(
        transfer::move(wire), 5000, transport::ResponsePort{[self = access_, id = std::string(*id), port](transport::Response response) {
          auto* receipt = std::get_if<sidecar::Receipt>(&response);
          if(!receipt || !receipt->accepted) std::fputs("plugin observation not accepted\n", stderr);
          if(auto pending = self->owner_->overflow_.extract(id); !pending.empty() && !pending.mapped().empty() && self->owner_->observing_.contains(id))
            self->owner_->event(&id, port, std::exchange(pending.mapped(), {}));
        }});
  }
  void observe(std::string wire) noexcept {
    auto item = Json::parse(wire, nullptr, false);
    if(!item.is_object()) return;
    if(item.contains("topic") && item["topic"] == "runtime.snapshot") snapshot_.assign(wire);
    else if(item.contains("state")) snapshot_.assign(Json{{"topic", "runtime.snapshot"}, {"event", std::exchange(item["state"], {})}}.dump());
    for(auto id = observing_.cbegin(); id != observing_.cend(); ++id) {
      auto entry = sessions_.find(*id);
      if(entry != sessions_.end() && entry->second->active()) event(&*id, entry->second->port(), wire);
    }
  }
  void bindings(ToolBindingWork job, BindReply reply) noexcept {
    std::visit(ff_static::bind_once([this](BindReply done, auto work) { change(transfer::move(work), transfer::move(done)); }, transfer::move(reply)),
               transfer::move(job));
  }
  void prepare_links(std::string name, Members const* members, Notify done) noexcept {
    links_.prepare(transfer::move(name), &installation_.links, members, &sessions_, transfer::move(done));
  }
  // Several endpoint tickets can name one device. Never pick an arbitrary
  // process while two generations are visible or accept an ACK on its successor.
  auto tool_session(std::string id) {
    auto direct = sessions_.find(id);
    if(direct != sessions_.end()) return direct;
    auto grant = installation_.grants.find(id);
    if(grant == installation_.grants.end() || !grant->second.physical) return sessions_.end();
    std::optional<decltype(direct)> match;
    for(auto it = presenters_.cbegin(); it != presenters_.cend(); ++it) {
      auto pos = sessions_.find(it->second.session);
      if(pos == sessions_.end() || !pos->second->active() || pos->second->identity() != id || pos->second->attachment() != it->second.attachment) continue;
      if(match && *match != pos) return sessions_.end();
      match.emplace(pos);
    }
    return match.value_or(sessions_.end());
  }
  void invoke(ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept {
    auto current = generations_.find(input.generation);
    if(current == generations_.end()) return reply->finish(failure("plugin", "stale_generation", "Use the current tool catalogue.", false));
    auto route = current->second.routes.find(input.alias);
    if(route == current->second.routes.end() || route->second.rule.canonical != input.canonical || route->second.rule.visibility != input.mode)
      return reply->finish(*invocation_failure("unknown_tool", "plugin", input.alias));
    auto id = route->second.id;
    if(route->second.rule.restricted() && builtin_.contains(id)) return reply->finish(*invocation_failure("approval_unavailable", id, {}));
    if(auto local = builtin_.find(id); local != builtin_.end()) return local->second->start(transfer::move(input), transfer::move(reply));
    auto session = tool_session(id);
    if(session == sessions_.end()) return reply->finish(failure(id, "provider_unavailable", "Check the channel attachment before retrying.", false));
    auto port = session->second->port();
    if(installation_.grants.at(id).physical) return submit(transfer::move(id), port, transfer::move(input), transfer::move(reply));
    if(port->unavailable())
      return reply->finish(failure(id, "provider_unavailable", "Plugin attachment unavailable. Check recovery status before retrying.", false));
    port->activate(Notify{ff_static::bind_once(
        [self = access_, port](auto id, auto input, auto reply, int rc) {
          if(rc) return reply->finish(failure(id, "plugin_unavailable", "Plugin unavailable. Inspect the installed attachment before retrying.", false));
          auto current = self->owner_->generations_.find(input.generation);
          if(current == self->owner_->generations_.end())
            return reply->finish(failure(id, "stale_generation", "Check the installed plugin generation.", false));
          self->owner_->prepare_links(
              id, &current->second.installed,
              Notify{ff_static::bind_once(
                  [self, port](auto id, auto input, auto reply, int rc) {
                    if(rc)
                      return reply->finish(failure(id, "peer_unavailable", "A granted service is unavailable. Inspect its attachment before retrying.", false));
                    self->owner_->submit(transfer::move(id), port, transfer::move(input), transfer::move(reply));
                  },
                  id, transfer::move(input), transfer::move(reply))});
        },
        id, transfer::move(input), transfer::move(reply))});
  }
  void deadline(Id generation, std::string wire, DeadlineReplyOwner reply, size_t next, int earliest) noexcept {
    auto current = generations_.find(generation);
    if(current == generations_.end()) return reply->finish(-1);
    auto const* schedule = &current->second.deadlines;
    if(next >= schedule->size()) return reply->finish(earliest);
    auto const* name = &(*schedule)[next];
    auto endpoint = sessions_.at(*name)->port();
    // A failed device cannot suppress independent deadlines in this publication.
    // Keep the earlier healthy alarm and give the failed participant a bounded retry.
    int retry = earliest > 0 ? std::min(2000, earliest) : 2000;
    if(!endpoint->active()) return deadline(generation, transfer::move(wire), transfer::move(reply), next + 1, retry);
    bool destinations = installation_.grants.at(*name).spec.contract.contains("turn_destinations");
    endpoint->begin_sweep();
    prepare_links(
        *name, &current->second.installed,
        Notify{ff_static::bind_once(
            [self = access_, endpoint, generation, next, earliest, retry, destinations, attachment = endpoint->attachment()](auto wire, auto done, int rc) {
              if(rc || !endpoint->active() || attachment != endpoint->attachment()) {
                endpoint->end_sweep();
                stdio::line(stderr, {"plugin ", endpoint->identity(), " deadline peer unavailable"});
                return self->owner_->deadline(generation, transfer::move(wire), transfer::move(done), next + 1, retry);
              }
              auto body = destinations ? wire : std::string("[]");
              endpoint->request<sidecar::Deadline>(
                  transfer::move(body), 30000,
                  transport::ResponsePort{ff_static::bind_once(
                      [self, endpoint, generation, next, earliest, retry, attachment](auto wire, auto done, transport::Response result) {
                        endpoint->end_sweep();
                        auto* value = std::get_if<sidecar::Receipt>(&result);
                        if(!value || !value->accepted || attachment != endpoint->attachment()) {
                          stdio::line(stderr, {"plugin ", endpoint->identity(), " deadline unconfirmed"});
                          return self->owner_->deadline(generation, transfer::move(wire), transfer::move(done), next + 1, retry);
                        }
                        int delay = -1;
                        auto end = value->body.data() + value->body.size();
                        auto parsed = std::from_chars(value->body.data(), end, delay);
                        if(parsed.ec != std::errc{} || parsed.ptr != end || delay < 0) {
                          endpoint->protocol_error(attachment);
                          return self->owner_->deadline(generation, transfer::move(wire), transfer::move(done), next + 1, retry);
                        }
                        const auto wake = delay && (!earliest || delay < earliest) ? delay : earliest;
                        self->owner_->deadline(generation, transfer::move(wire), transfer::move(done), next + 1, wake);
                      },
                      transfer::move(wire), transfer::move(done))});
            },
            transfer::move(wire), transfer::move(reply))});
  }
  void start_deadline(Id generation, channel::TaskDestinations defaults, DeadlineReplyOwner reply) noexcept {
    deadline(generation, routes(&defaults).dump(), transfer::move(reply), 0, 0);
  }
  void control(Id generation, std::string wire, ControlReplyOwner reply) noexcept {
    auto it = generations_.find(generation);
    auto data = Json::parse(wire, nullptr, false);
    if(it == generations_.end() || !data.is_object() || !data.contains("owner") || !data["owner"].is_string() || !data.contains("binding") ||
       !data["binding"].is_number_unsigned())
      return reply->finish({});
    auto pos = it->second.installed.find(data["owner"].get<std::string>());
    if(pos == it->second.installed.end() || pos->second != data["binding"] || !sessions_.contains(pos->first) ||
       !installation_.grants.at(pos->first).spec.contract.contains("controls"))
      return reply->finish({});
    auto const* declaration = &installation_.grants.at(pos->first).spec.contract;
    if(!declaration->contains("post_events") || (*declaration)["post_events"] != "notice.v1") data.erase("control_scope");
    auto port = sessions_.find(pos->first)->second->port();
    struct ControlStart {
      Bus self;
      Endpoint port;
      std::string id;
      Json data;
      ControlReplyOwner reply;
      void operator()(int rc) noexcept {
        if(rc) return reply->finish({});
        std::string loan;
        if(data.contains("text_loan")) {
          auto* request = &data["text_loan"];
          if(!request->is_array() || request->size() != 3 || !(*request)[0].is_string() || !(*request)[1].is_number_unsigned() ||
             !(*request)[2].is_number_unsigned() || (*request)[1] > INT_MAX || (*request)[2] > INT_MAX)
            return reply->finish({});
          loan.assign("text:" + (*request)[0].get<std::string>());
          auto link = self->owner_->loop_->issue();
          if(!link || !self->owner_->loans_.emplace(loan, std::pair{id, port->attachment()}).second) return reply->finish({});
          if(!port->transfer((*request)[1].get<int>(), link) || !port->transfer((*request)[2].get<int>(), link)) {
            self->owner_->loans_.erase(loan);
            port->retire(Notify{[](int status) {
              if(status) std::fputs("incomplete text transfer retirement failed\n", stderr);
            }});
            return reply->finish({});
          }
          wire_json::replace(request, Json::array({(*request)[0], link}));
        }
        auto timeout = loan.empty() ? 30000U : 3600000U;
        port->request<sidecar::Control>(
            data.dump(), timeout,
            transport::ResponsePort{[self = self, loan = transfer::move(loan), answer = std::exchange(reply, {})](transport::Response response) {
              if(!loan.empty()) self->owner_->loans_.erase(loan);
              auto* result = std::get_if<sidecar::Receipt>(&response);
              answer->finish(result && result->accepted ? std::exchange(result->body, {}) : std::string{});
            }});
      }
    };
    port->activate(Notify{ControlStart{access_, port, pos->first, transfer::move(data), transfer::move(reply)}});
  }
  void settled(std::string key, ToolFacetDeliveryAction action, Settlement reply, bool ok) noexcept {
    if(action != ToolFacetDeliveryAction::commit) {
      auto detached = adopted_.extract(key);
      if(action == ToolFacetDeliveryAction::abort && !detached.empty()) {
        // No publication took place. Retract only our exact copy, including
        // when the old attachment exited before receiving Abort.
        return snapshot_work(std::exchange(detached.mapped(), {}),
                             Once<snapshot_io::Completion>{
                                 [ok, reply = transfer::move(reply)](snapshot_io::Completion result) { reply->finish(ok && written(&result) ? 0 : -1); }});
      }
    }
    reply->finish(ok ? 0 : -1);
  }
  void settle(std::string key, ToolFacetDeliveryAction action, Settlement reply) noexcept {
    auto sep = key.find(':');
    auto next = key.find(':', sep == key.npos ? key.size() : sep + 1);
    if(next == key.npos) return reply->finish(-1);
    if(key.starts_with("local:")) {
      auto entry = builtin_.find(key.substr(sep + 1, next - sep - 1));
      if(entry == builtin_.end()) return reply->finish(-1);
      return entry->second->settle(key.substr(next + 1), action, transfer::move(reply));
    }
    auto record = tool_session(key.substr(0, sep));
    if(record == sessions_.end()) return settled(transfer::move(key), action, transfer::move(reply), false);
    auto port = record->second->port();
    auto token = key.substr(next + 1);
    if(key.substr(sep + 1, next - sep - 1) != std::to_string(port->attachment()) || !port->reserved(token))
      return settled(transfer::move(key), action, transfer::move(reply), false);
    // A commit still needs ACK or abort. A terminal call always retires its
    // local credit, even if the peer effect remains unconfirmed.
    std::optional<softusb::Reservation<Endpoint>> terminal;
    if(action != ToolFacetDeliveryAction::commit) terminal.emplace(port, token);
    transport::ResponsePort complete = transport::ResponsePort{ff_static::bind_once(
        [self = access_, action](auto terminal, auto key, auto reply, transport::Response result) {
          if(terminal) terminal->release();
          auto* rc = std::get_if<sidecar::Receipt>(&result);
          self->owner_->settled(transfer::move(key), action, transfer::move(reply), rc && rc->accepted);
        },
        transfer::move(terminal), transfer::move(key), transfer::move(reply))};
    switch(action) {
    case ToolFacetDeliveryAction::commit:
      port->request<sidecar::Commit>(transfer::move(token), 5000, transfer::move(complete));
      break;
    case ToolFacetDeliveryAction::abort:
      port->request<sidecar::Abort>(transfer::move(token), 5000, transfer::move(complete));
      break;
    case ToolFacetDeliveryAction::acknowledge:
      port->request<sidecar::Acknowledge>(transfer::move(token), 5000, transfer::move(complete));
      break;
    }
  }
  void lifecycle(ToolFacetLifecycleKind kind, std::string turn, std::optional<channel::UserRoute> origin, channel::TaskDestinations defaults) noexcept {
    if(kind == ToolFacetLifecycleKind::begin_turn && origin && !origin->endpoint.empty()) {
      auto display = pin(&*origin);
      turns_.emplace(turn, Routes{*transfer::move(origin), transfer::move(defaults), transfer::move(display)});
    }
    if(kind == ToolFacetLifecycleKind::interrupt_turn || kind == ToolFacetLifecycleKind::end_turn) turns_.erase(turn);
    for(auto it = builtin_.cbegin(); it != builtin_.cend(); ++it) it->second->lifecycle(kind, turn);
    if(kind != ToolFacetLifecycleKind::interrupt_turn) return;
    for(auto active = calls_.begin(); active != calls_.end(); ++active) {
      auto* call = &active->second;
      if(active->first.first != turn) continue;
      call->interrupted = true;
      if(call->card) {
        auto const* display = &call->card->display;
        auto it = sessions_.find(display->session);
        if(it != sessions_.end() && it->second->attachment() == display->attachment)
          it->second->request<sidecar::Cancel>(std::to_string(call->card->serial), 2500, transport::ResponsePort{[](transport::Response answer) {
                                                 if(!std::holds_alternative<sidecar::Receipt>(answer))
                                                   std::fputs("approval cancellation unconfirmed\n", stderr);
                                               }});
      }
      if(call->serial && call->endpoint->attachment() == call->attachment)
        call->endpoint->request<sidecar::Cancel>(std::to_string(call->serial), 2500, transport::ResponsePort{[](transport::Response reply) {
                                                   if(!std::holds_alternative<sidecar::Receipt>(reply)) std::fputs("plugin cancellation unconfirmed\n", stderr);
                                                 }});
    }
  }
};
using Bus = decltype(std::declval<Directory const>().port());
class Tools final {
  Bus bus_;
  ToolFacetManifest initial_;

public:
  Tools(Bus bus, ToolFacetManifest manifest) : bus_(transfer::move(bus)), initial_(transfer::move(manifest)) {}
  std::variant<ToolFacetManifest, std::string> describe() noexcept { return std::exchange(initial_, {}); }
  void start(ToolFacetInvokeRequest input, ToolReplyOwner reply) noexcept {
    if(!bus_->post<&Directory::invoke>(transfer::move(input), transfer::move(reply))) std::fputs("plugin call queue full\n", stderr);
  }
  void start_bindings(ToolBindingWork work, BindReply reply) noexcept {
    if(!bus_->post<&Directory::bindings>(transfer::move(work), transfer::move(reply))) std::fputs("plugin binding queue full\n", stderr);
  }
  bool lifecycle(ToolFacetLifecycleKind kind, std::string turn, std::optional<channel::UserRoute> origin, channel::TaskDestinations routes) noexcept {
    return bus_->post<&Directory::lifecycle>(transfer::move(kind), transfer::move(turn), transfer::move(origin), transfer::move(routes));
  }
  void start_deadline(Id generation, channel::TaskDestinations routes, DeadlineReplyOwner reply) noexcept {
    if(!bus_->post<&Directory::start_deadline>(transfer::move(generation), transfer::move(routes), transfer::move(reply)))
      std::fputs("plugin deadline queue full\n", stderr);
  }
  void start_control(Id generation, std::string wire, ControlReplyOwner reply) noexcept {
    if(!bus_->post<&Directory::control>(transfer::move(generation), transfer::move(wire), transfer::move(reply)))
      std::fputs("plugin control queue full\n", stderr);
  }
  bool asynchronous_delivery() const noexcept { return true; }
  void start_delivery(std::string key, ToolFacetDeliveryAction action, Settlement reply) noexcept {
    if(!bus_->post<&Directory::settle>(transfer::move(key), transfer::move(action), transfer::move(reply))) std::fputs("plugin delivery queue full\n", stderr);
  }
};
class Retirement final {
  std::optional<Bus> custody_;

public:
  explicit Retirement(Bus bus) : custody_(transfer::move(bus)) {}
  bool close() noexcept {
    custody_.reset();
    return true;
  }
};
// Invoked on the existing Memory review worker. The resident loop never
// waits on the source Manager or admits a different plugin as verifier.
class ProducerProof final {
  DevicePost post_;

public:
  explicit ProducerProof(DevicePost post) : post_(transfer::move(post)) {}
  ReviewSourceReceipt invoke(std::string source) noexcept {
    using Code = memory::review_coordinator::FacetCode;
    DeviceCall call{{}, sidecar::Review::id, transfer::move(source)};
    call.deadline = 6500;
    if(auto receipt = lifecycle_request(&post_, transfer::move(call))) {
      auto pair = Json::parse(*receipt, nullptr, false);
      if(pair.is_array() && pair.size() == 2 && pair[0].is_number_unsigned() && pair[1].is_string() && pair[1].get_ref<std::string const&>().size() <= 256) {
        if(pair[0] == 0 && pair[1] == "") return {Code::ok, {}};
        if(pair[0] == 2) return {Code::refused, "Memory proposal source no longer matches the producer."};
      }
    }
    return {Code::unavailable, "Memory proposal producer verification unavailable."};
  }
};
class Ports final {
  ChannelRecovery recovery_;
  LanguageRuntimeOptions runtime_;
  std::unique_ptr<Directory> directory_;
  // The physical memory image can be opened before tool declarations are
  // known, and by an offline store owner with no execution or channel port.
  std::string root_;
  std::unique_ptr<Directory> lexical_;
  std::optional<Declaration> terms_;
  bool ensure() noexcept {
    if(directory_) return true;
    auto dir = std::make_unique<Directory>(Installation{});
    auto result = dir->open();
    if(auto* error = std::get_if<std::string>(&result)) {
      stdio::line(stderr, {"physical device startup: ", error->c_str()});
      return false;
    }
    lease::access::make_rw(directory_).assign(transfer::move(dir));
    return true;
  }
  DevicePost device() const {
    return [bus = directory_->port()](DeviceCall call, DeviceDone reply) { return bus->post<&Directory::device>(transfer::move(call), transfer::move(reply)); };
  }

public:
  explicit Ports(LanguageRuntimeOptions runtime, std::string root) : runtime_(transfer::move(runtime)), root_(transfer::move(root)) {}
  ToolFacetScope create_tool_facet(std::string root, ToolFacetMount mount) noexcept {
    if(directory_) return {};
    auto found = discover(transfer::move(root), runtime_, transfer::move(mount));
    if(auto* error = std::get_if<std::string>(&found)) {
      stdio::line(stderr, {"plugin hub admission: ", error->c_str()});
      return {};
    }
    lease::access::make_rw(directory_).assign(std::make_unique<Directory>(std::get<Installation>(transfer::move(found))));
    auto result = directory_->open();
    if(auto* error = std::get_if<std::string>(&result)) {
      stdio::line(stderr, {"plugin hub startup: ", error->c_str()});
      directory_.reset();
      return {};
    }
    return {port::make<ToolFacet, Tools>(directory_->port(), std::get<ToolFacetManifest>(transfer::move(result))),
            port::make<ToolFacetRetirement, Retirement>(directory_->port()), directory_->take_inbox()};
  }
  bool retire(bool all_joined) noexcept {
    if(!all_joined) return false;
    bool clean = !directory_ || directory_->close();
    return (!lexical_ || lexical_->close()) && clean;
  }
  std::function<bool(std::string)> observation_port(std::string) noexcept {
    if(!ensure()) return {};
    return [bus = directory_->port()](std::string wire) { return bus->post<&Directory::observe>(transfer::move(wire)); };
  }
  bool observes() const noexcept { return true; }
  port::Owner<HumanQueuePort> create(std::string module, std::string ticket, channel::CommandMenu menu, ChannelGeneration generation) noexcept {
    if(module != "pal.channel.native_installed_provider" || !ensure()) return {};
    return channel_port(device(), runtime_, transfer::move(ticket), transfer::move(menu), transfer::move(generation), &recovery_);
  }
  bool refresh_channel_menu(ChannelGeneration generation, channel::CommandMenu menu) noexcept {
    return directory_ && channel_menu(device(), transfer::move(generation), transfer::move(menu));
  }
  ChannelRelease release_channel(std::string module, ChannelGeneration generation) noexcept {
    if(!directory_ || module != "pal.channel.native_installed_provider") return ChannelRelease::unsupported;
    if(recovery_.isolated.contains(generation.first_ticket)) {
      auto post = device();
      if(!lifecycle_request(&post, {"channel:" + generation.first_ticket, 0, "fault_join"})) return ChannelRelease::failed;
      recovery_.isolated.erase(generation.first_ticket);
      return ChannelRelease::released;
    }
    return channel_release(device(), transfer::move(generation));
  }
  ArchiveTokenizer archive_tokenizer() noexcept {
    if(root_.empty()) return {};
    if(!lexical_) {
      auto command = tokenizer_launch(root_, runtime_);
      if(auto* failure = std::get_if<std::string>(&command)) {
        stdio::line(stderr, {"memory tokenizer unavailable: ", failure->c_str()});
        return {};
      }
      auto owner = std::make_unique<Directory>(Installation{});
      if(std::holds_alternative<std::string>(owner->open())) return {};
      terms_.emplace(std::get<Declaration>(transfer::move(command)));
      lease::access::make_rw(lexical_).assign(transfer::move(owner));
    }
    DevicePost post = [bus = lexical_->port()](DeviceCall call, DeviceDone reply) {
      return bus->post<&Directory::device>(transfer::move(call), transfer::move(reply));
    };
    // DSO ABI is synchronous on its storage worker. Resident never enters
    // Python. ASCII batches bypass this operation in search_terms.
    return [post = transfer::move(post), command = *terms_](std::string input) {
      auto reply = lifecycle_request(&post, {"archive_terms", sidecar::Tokenize::id, transfer::move(input), command});
      if(!reply) std::fputs("memory tokenization receipt missing\n", stderr);
      return reply ? std::exchange(*reply, {}) : std::string{};
    };
  }
  port::Owner<ReviewProviderFactory> create_review(std::string module, ReviewProviderSelection selection, bool refresh) noexcept {
    if(!has_native_review_image(module, selection.provider) || (!root_.empty() && root_ != selection.root)) return {};
    if(root_.empty()) root_.assign(selection.root);
    auto tokens = archive_tokenizer();
    if(!tokens) return {};
    return mounted_review::mount(transfer::move(selection), refresh, transfer::move(tokens));
  }
  port::Owner<ReviewSourceOperation> create_workflow_review_source(std::string root) noexcept {
    if(!directory_ || root != root_) return {};
    return port::make<ReviewSourceOperation, ProducerProof>(device());
  }
  port::Owner<PluginTextPort> create_text(std::string token) noexcept {
    if(!directory_ || token.size() != 32 || token.find_first_not_of("0123456789abcdef") != token.npos) return {};
    return port::make<PluginTextPort, TextPort>(device(), transfer::move(token));
  }
};
}
port::Owner<LanguagePortFactory> make_sidecar_ports(LanguageRuntimeOptions runtime, std::string root) noexcept {
  return port::create<LanguagePortFactory, sidecar_host::Ports>(transfer::move(runtime), transfer::move(root));
}
}
