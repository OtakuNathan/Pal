#pragma once
#include <pal_native/bind_once.hpp>
#include "../include/pal_native/stdio_line.hpp"
#include "pal_native/interop/posix/process/child.hpp"
#include <pal_native/interop/uv/handle.hpp>
#include <pal_native/storage/owner.hpp>
#include <pal_native/transfer.hpp>
#include <pal_native/read_range.hpp>
#include <pal_native/json_write.hpp>
#include <span>
#include "native_tool_execution.hpp"
#include "plugin_override.hpp"
#include "../persistence/io.hpp"
#include <openssl/rand.h>
#include <uv.h>
#include <sys/wait.h>
#include "../config/plugin_service.hpp"
#include "../config/plugin_management.hpp"
#include "../config/plugin_batch.hpp"
#include "../config/plugin_data.hpp"
#include "../config/plugin_preferences.hpp"
#include "../config/plugin_retirement.hpp"
#include <lease/lease.hpp>
#define SM_DEF "control_text_join.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::bootstrap {
namespace pd = config::plugin_data;
namespace pb = config::plugin_batch;
namespace graph = config::plugin_dependency;
namespace pm = config::plugin_management;
namespace pa = config::plugin_attach;
namespace pr = config::plugin_retirement;

// A single host owns the changing route table. The callback port is stable
// across publication, even though the dispatch implementation is replaced.
// Only independent installed providers have an empty dependency closure.
struct NativeToolExecutionHost::Management {
  using Finish = std::function<void(ToolPluginReceipt)>;
  using Status = pa::Status;
  using Code = pa::Code;
  struct Registration {
    bool attached = true, enabled = true;
    std::string cleanup_error{};
    bool default_enabled = true;
    std::vector<std::string> dependencies{};
    std::set<std::string> suspended_by{};
    std::string channel_version{};
    std::uint64_t channel_revision = 1;
    pm::Source source = pm::Source::first_party;
    // Registry revisions can change while the plugin remains attached.
    std::uint64_t mount_generation{};
    std::optional<DiscoveredService> discovered{};
    std::string community_version{}, load_error{}, repaired_version{};
  };
  struct Transaction {
    Transaction() : batch{}, management{}, retirement{}, attachment{} {}
    std::string id, target;
    Finish finish;
    pb::Owner batch;
    std::optional<pb::Step> detaching{};
    struct Frame {
      std::string id;
      std::optional<pa::Step> step;
    };
    std::vector<Frame> path{};
    std::uint64_t correlation{};
    bool changed = false, unloaded = false, enabling = false;
    std::string verified_version{};
    bool write_unknown = false, reconciliation_only = false, refresh = false, replacing = false;
    std::string error{};
    pm::Owner management;
    pr::Owner retirement;
    pa::Owner attachment;
    std::optional<pm::Step> parent{};
    std::optional<pr::Step> retiring{};

    std::optional<ToolFacetManifest> staged{};
    bool first_publication{};
    std::uint64_t candidate{};
    std::optional<std::uint64_t> switch_ticket{};
    bool idle_confirmed = false;
  };
  struct Join final : jacquard::ControlTextJoinPhase::Machine<Join> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
  };
  struct TextLoan {
    persistence::Descriptor reader, writer;
    PluginControlReply reply{};
    std::optional<ControlTextFault> failure{};
    Join phase{};
  };
  // Observe only our direct children, without stealing libuv's waitpid receipt.
  // The PID is never used to signal a process or authorize an RPC.
  struct Watch {
    int pid{};
    std::vector<std::string> blocked{};
    config::plugin_service::Lifetime lifetime;
  };
  struct Clock : uv_timer_t {
    std::function<void()> tick, closed;
    explicit Clock(std::function<void()> action) : uv_timer_t{}, tick(transfer::move(action)) {}
    static void fire(uv_timer_t* timer) noexcept {
      auto invoke = static_cast<Clock*>(timer)->tick;
      invoke();
    }
    struct Close {
      void operator()(Clock* timer) const noexcept {
        lease::access::make_rw(timer->tick).assign(std::function<void()>{});
        auto handle = interop::uv_handle(static_cast<uv_timer_t*>(timer));
        uv_handle_set_data(handle, timer);
        uv_close(handle, [](uv_handle_t* raw) {
          auto* clock = static_cast<Clock*>(uv_handle_get_data(raw));
          auto done = std::exchange(clock->closed, {});
          { std::unique_ptr<Clock> retired(clock); }
          if(done) done();
        });
      }
    };
  };
  struct Ports {
    ChannelPluginPort channels{};
    PublishPluginCommands publish_controls{};
    ResolvePluginAction resolve_action{};
    std::map<std::string, ControlTextCapture> control_captures{};
    std::map<std::string, ControlTextOpen> control_text{};
    std::map<std::string, ControlReviewBinding> control_reviews{};
  };
  struct State {
    Ports ports;
    lease::access::exclusive_access<NativeToolExecutionHost> host;
    std::map<std::string, Registration> entries;
    std::uint64_t issued;
    std::optional<Transaction> current;
    std::set<std::string> pending, preparing, prepared, cancelling, opening;
    std::map<std::string, std::function<bool()>> faults;
    std::set<std::string> reported;

    std::string replacement_job{}, replacement_id{};
    std::string database{};
    std::map<std::string, Transaction> unconfirmed{};
    std::vector<std::string> order{};
    State(lease::access::exclusive_access<NativeToolExecutionHost> owner, std::uint64_t generation, Ports endpoints)
        : ports(transfer::move(endpoints)), host(transfer::move(owner)), issued(generation) {}
    struct Grant {
      std::uint64_t mount, binding, review_slot = 0;
    };
    std::map<std::string, Grant> controls{};
    PluginControlDone control_done{}, preview_terminal{};
    std::vector<model::replay::CatalogBinding> captured{};
    std::optional<TextLoan> loan{};
    bool review_pending = false, timer_control = false;
    std::optional<ControlReviewReply> review_reply{};
    std::unique_ptr<Clock, Clock::Close> clock{};
    std::map<std::string, Watch> watches{};
    std::map<std::string, ProviderOverride> groups{};
    // A failed retirement transaction is not consent to switch to
    // the basic provider. Require successful explicit reconciliation.
    std::set<std::string> failed_withdrawals{}, composites{};
    std::unordered_map<std::string, int> managers{};
    std::unordered_map<std::string, std::vector<std::string>> probes{};
  };
  std::unique_ptr<State> state;
  lease::access::shared_access<Management const> continuation = lease::access::make_ro(std::as_const(*this));
  explicit Management(lease::access::exclusive_access<NativeToolExecutionHost> host, std::uint64_t generation, Ports endpoints)
      : state(storage::try_owner<State>(transfer::move(host), generation, transfer::move(endpoints))) {}

  std::optional<std::vector<std::string>> manager_routes(std::string id) const;
  bool fenced(std::string_view alias) const {
    if(!state->current) return false;
    auto group = state->groups.find(state->current->target);
    if(group != state->groups.end() && group->second.covers(alias)) return true;
    if(!state->current->retiring) return false;
    auto it = state->probes.find(state->current->target);
    return it != state->probes.end() && std::ranges::find(it->second, alias) != it->second.end();
  }
  void idle_proof(std::uint64_t generation, ToolBindingOutcome result) const {
    auto proof = std::get_if<ToolBindingIdle>(&result);
    if(!proof || proof->generation != generation || generation != state->host->generation())
      return idle_refused("Plugin idle check unavailable. Inspect the current attachment before retrying.");
    if(!proof->idle) return idle_refused("Plugin busy. Finish the active sessions and settle outstanding deliveries before switching.");
    state->current->idle_confirmed = true;
    retired(pa::CallbackReceipt{Status::ok, {}});
  }
  void probe_idle() const {
    auto* tx = &*state->current;
    auto generation = state->host->generation();
    auto* entry = &state->entries.find(tx->target)->second;
    auto prefix = entry->source == pm::Source::third_party ? "pal.community." : "pal.plugins_builtin.";
    auto result =
        state->host->submit_binding(ToolBindingProbe{generation, prefix + tx->target + ".native_tools"},
                                    [port = continuation, generation](ToolBindingOutcome result) { port->idle_proof(generation, transfer::move(result)); });
    if(result != Enqueue::queued)
      idle_refused(result == Enqueue::full ? "Execution busy. Wait for outstanding calls and deliveries to finish."
                                           : "Plugin idle proof could not be requested.");
  }
  void idle_refused(std::string reason) const {
    state->current->error.assign(reason);
    retired(pa::CallbackReceipt{Status::error, transfer::move(reason)});
  }
  bool lost_override(std::string_view alias) const {
    return read_range::any(state->failed_withdrawals.cbegin(), state->failed_withdrawals.cend(),
                           [this, alias](std::string const* id) { return state->groups.at(*id).covers(alias); });
  }
  bool unavailable(std::string_view alias) const {
    for(auto item = state->watches.begin(); item != state->watches.end(); ++item) {
      auto* watch = &item->second;
      if(std::ranges::find(watch->blocked, alias) != watch->blocked.end()) return true;
    }
    return false;
  }
  bool supervise(uv_loop_t* loop) const {
    auto timer = storage::try_owner<Clock>([port = continuation] { port->observe_children(); });
    if(!timer || uv_timer_init(loop, timer.get())) return false;
    std::unique_ptr<Clock, Clock::Close> pending(timer.release());
    uv_unref(interop::uv_handle(static_cast<uv_timer_t*>(pending.get())));
    if(uv_timer_start(pending.get(), Clock::fire, 0, 250)) return false;
    lease::access::make_rw(state->clock).assign(transfer::move(pending));
    return true;
  }
  void after_deadline_write() const noexcept;
  bool current_generation(std::uint64_t id) const noexcept { return state->host->generation() == id; }
  Enqueue submit_control(PluginControlInput input, std::string text, PluginControlDone done) const noexcept {
    return state->host->submit_control(transfer::move(input), transfer::move(text), transfer::move(done));
  }
  Enqueue schedule_deadline(channel::TaskDestinations routes, std::function<void(int)> done) const noexcept {
    return state->host->submit_deadline(transfer::move(routes), transfer::move(done));
  }
  Enqueue submit_review(std::string, ir::Json, PluginControlDone, PluginControlDone) const;
  void execute_review(ir::Json request, PluginControlDone preview) const {
    lease::access::make_rw(state->preview_terminal).assign(transfer::move(preview));
    resolve_endpoints(transfer::move(request));
  }
  bool discover(std::vector<Discovery>) const;
  Enqueue defer_attachment(std::string id, Finish done) const {
    if(!manages(id)) return Enqueue::invalid;
    return state->host->defer_attachment(transfer::move(id), transfer::move(done));
  }
  bool reserve_replacement(std::string, std::string) const;
  bool release_replacement(std::string_view) const;
  bool forget_replaced(std::string_view, std::string) const;
  PluginMemberships snapshot() const;
  std::vector<std::string> detached() const;
  void release_continuation() const { state->host->release_continuation(); }
  void startup_done(std::string id, ToolBindingOutcome result) const {
    if(!state->preparing.erase(id) || state->cancelling.contains(id)) return;
    auto* entry = &state->entries.at(id);
    if(auto* error = std::get_if<std::string>(&result)) {
      entry->load_error.assign(*error);
      stdio::line(stderr, {"plugin ", id.c_str(), " initial fault: ", error->c_str()});
    } else state->prepared.insert(id);
    progress();
  }
  void published_initial(std::string id, ToolPluginReceipt result) const {
    if(!result.ok) state->entries.at(id).load_error.assign(result.diagnostic);
    stdio::line(stderr, {"plugin ", id.c_str(), result.ok ? " initial registered" : " initial fault: ", result.diagnostic.c_str()});
    progress();
  }
  void withdrawn_fault(std::string id, ToolPluginReceipt result) const {
    if(state->groups.contains(id)) state->failed_withdrawals.insert(id);
    if(result.ok) stdio::line(stderr, {"plugin ", id.c_str(), " routes withdrawn; explicit attach required"});
    else stdio::line(stderr, {"plugin ", id.c_str(), " route withdrawal failed: ", result.diagnostic.c_str()});
    state->entries.at(id).load_error.assign(result.ok ? "Plugin disconnected. Inspect and attach or reload." : result.diagnostic);
  }
  void cancelled_start(std::string id, Finish finish, ToolBindingOutcome result) const {
    state->cancelling.erase(id);
    state->preparing.erase(id);
    state->prepared.erase(id);
    auto* idle = std::get_if<ToolBindingIdle>(&result);
    auto ok = idle && idle->idle;
    auto* entry = &state->entries.at(id);
    if(ok) {
      state->failed_withdrawals.erase(id);
      entry->load_error.clear();
    } else entry->load_error.assign("Plugin startup cancellation unconfirmed");
    finish({ok, ok, ok, false, state->host->generation(), entry->load_error, entry->enabled});
  }
  void stop_preparations() const {
    state->pending.clear();
    state->opening.clear();
    // Preparation holds an Execution pin. Cancel it before closing the
    // binding lane, otherwise quiesce can wait for a dead peer's deadline.
    for(auto it = state->preparing.cbegin(); it != state->preparing.cend(); ++it) {
      if(!state->cancelling.insert(*it).second) continue;
      auto sent =
          state->host->submit_binding(ToolBindingProbe{state->host->generation(), *it, BindingProbe::cancel_prepare}, [id = *it](ToolBindingOutcome result) {
            if(auto* error = std::get_if<std::string>(&result)) stdio::line(stderr, {"plugin ", id.c_str(), " cancel failed: ", error->c_str()});
          });
      if(sent != Enqueue::queued) stdio::line(stderr, {"plugin ", it->c_str(), " shutdown cancellation unavailable"});
    }
  }
  void progress() const {
    if(!state->clock) return;
    for(auto it = state->pending.begin(); it != state->pending.end();) {
      auto id = *it++;
      auto* entry = &state->entries.at(id);
      if(!entry->enabled || entry->attached) {
        stdio::line(stderr, {"plugin ", id.c_str(), " initial skipped"});
        state->pending.erase(id);
        continue;
      }
      if(!entry->suspended_by.empty()) {
        if(read_range::any(entry->suspended_by.cbegin(), entry->suspended_by.cend(), [this](auto const* dep) {
             auto it = state->entries.find(*dep);
             return it == state->entries.end() || !it->second.enabled || !it->second.load_error.empty() ||
                    (!state->pending.contains(*dep) && !state->opening.contains(*dep) && !state->preparing.contains(*dep) && !state->prepared.contains(*dep) &&
                     (!state->current || state->current->id != *dep) && !it->second.attached);
           })) {
          stdio::line(stderr, {"plugin ", id.c_str(), " initial suspended"});
          state->pending.erase(id);
          continue;
        }
        continue;
      }
      state->pending.erase(id);
      state->preparing.insert(id);
      auto rc = state->host->submit_binding(ToolBindingProbe{state->host->generation(), id, BindingProbe::prepare},
                                            [port = continuation, id](ToolBindingOutcome value) { port->startup_done(id, transfer::move(value)); });
      if(rc != Enqueue::queued) {
        state->preparing.erase(id);
        entry->load_error.assign("Plugin preparation unavailable");
        stdio::line(stderr, {"plugin ", id.c_str(), " initial fault: preparation unavailable"});
      }
    }
    if(state->current || state->control_done || state->review_pending || !state->replacement_job.empty()) return;
    for(auto it = state->opening.begin(); it != state->opening.end();) {
      auto id = *it++;
      auto receipt = state->ports.channels.initial(id);
      if(!receipt) continue;
      state->opening.erase(id);
      if(!receipt->ok) {
        published_initial(id, transfer::move(receipt).value());
        return;
      }
      state->prepared.insert(id);
    }
    if(state->prepared.empty()) return;
    auto next = state->prepared.begin();
    if(state->host->invocations_pending())
      while(next != state->prepared.end() && state->groups.contains(*next)) ++next;
    if(next == state->prepared.end()) return;
    auto id = state->prepared.extract(next).value();
    auto rc = begin(
        id, ToolPluginAction::attach, [port = continuation, id](ToolPluginReceipt result) { port->published_initial(id, transfer::move(result)); }, {}, true);
    if(rc != Enqueue::queued) state->prepared.insert(id);
  }
  void observe_children() const {
    namespace service = config::plugin_service;
    progress();
    if(!state->clock || state->current || state->review_pending || state->control_done || !state->replacement_job.empty()) return;

    auto now = uv_now(state->clock->loop);
    for(auto item = state->managers.begin(); item != state->managers.end(); ++item) {
      auto pid = item->second;
      auto it = state->watches.find(item->first);
      if(it != state->watches.end() && it->second.pid == pid) continue;
      state->watches.erase(item->first);
      auto* watch = &state->watches.try_emplace(item->first).first->second;
      watch->pid = pid;
      auto started = watch->lifetime.launch();
      if(watch->lifetime.authenticated(started.generation, now).action != service::Action::available)
        stdio::line(stderr, {"plugin ", item->first.c_str(), " Manager watch failed"});
    }
    for(auto item = state->watches.begin(); item != state->watches.end(); ++item) {
      auto* watch = &item->second;
      auto binding = state->entries.find(item->first);
      if(binding == state->entries.end()) continue;
      auto* entry = &binding->second;
      if(!entry->enabled || !entry->suspended_by.empty() || !entry->cleanup_error.empty() || state->unconfirmed.contains(item->first)) continue;
      auto* life = &watch->lifetime;
      if(life->state() == service::S::Ready) {
        if(!entry->attached || !state->managers.contains(item->first)) continue;
        auto rc = interop::observe_exit(watch->pid);
        if(rc < 0 && errno != ECHILD) {
          if(errno != EINTR) stdio::line(stderr, {"plugin ", item->first.c_str(), " Manager observation failed (", std::to_string(errno), ")"});
          continue;
        }
        if(rc == 0) continue;
        if(auto routes = manager_routes(item->first)) lease::access::make_rw(watch->blocked).assign(transfer::move(routes).value());
        (void)life->exited(life->generation(), now);
        entry->load_error.assign("Manager exited. Inspect and reload the plugin.");
        stdio::line(stderr, {"plugin ", item->first.c_str(), " Manager exited; explicit reload required"});
      }
    }
    for(auto item = state->faults.cbegin(); item != state->faults.cend(); ++item) {
      auto found = state->entries.find(item->first);
      if(found == state->entries.end() || !found->second.attached || !item->second() || state->reported.contains(item->first)) continue;
      auto id = item->first;
      if(state->groups.contains(id)) {
        state->failed_withdrawals.insert(id);
        if(state->host->invocations_pending()) continue;
      }
      state->reported.insert(id);
      auto rc = begin(
          id, ToolPluginAction::detach, [port = continuation, id](ToolPluginReceipt result) { port->withdrawn_fault(id, transfer::move(result)); }, {}, true);
      if(rc != Enqueue::queued) state->reported.erase(id);
      return;
    }
  }
  // Bind only a materialized request. Letting JSON probe the FF storage
  // for range conversion would also find the unrelated FF end() via ADL.
  struct PendingControl {
    template <class Document>
      requires std::same_as<Document, ir::Json>
    explicit PendingControl(Document value) noexcept : request(transfer::move(value)) {}
    ir::Json request;
  };
  struct ControlWork {
    std::uint64_t generation;
    std::string wire;
  };
  std::uint64_t review_slot(std::string owner, std::span<PluginActionDeclaration const> actions) const {
    auto registration = state->ports.control_reviews.find(owner);
    if(registration == state->ports.control_reviews.end()) return 0;
    auto action = read_range::first(actions.begin(), actions.end(), [kind = std::string_view(registration->second.kind)](auto const* item) {
      return item->kind == kind && !item->require_confirmation && item->access == execution::GateMode::shared;
    });
    return action == actions.end() ? 0 : action->slot;
  }
  void timer_delivered() const { state->timer_control = false; }
  void review_due(std::uint64_t generation, int delay, int retry, std::function<void(int)> done, ir::Json request, std::string owner, std::string text) const {
    if(state->host->generation() != generation) return done(0);
    auto value = ir::Json::parse(text, nullptr, false);
    if(!value.is_object()) return done(-1);
    if(value.contains("delay") && value["delay"].is_number_unsigned()) {
      auto wake = value["delay"].get<std::uint64_t>();
      if(wake > std::numeric_limits<int>::max()) return done(-1);
      return done(!wake ? delay : !delay ? static_cast<int>(wake) : std::min(delay, static_cast<int>(wake)));
    }
    if(!state->replacement_job.empty() || state->review_pending || state->current || state->control_done) return done(retry);
    auto registered = state->ports.control_reviews.find(owner);
    if(registered == state->ports.control_reviews.end() || !value.contains("kind") || value["kind"] != registered->second.kind || !value.contains("scope") ||
       value["scope"] != owner || !value.contains("review_request") || value["review_request"] != true || !value.contains("confirm") ||
       value["confirm"] != false || !value.contains("text_endpoints") || value.contains("text_run"))
      return done(-1);
    wire_json::put(&request, "operation", "execute");
    wire_json::put(&request, "action", transfer::move(value));
    state->timer_control = true;
    lease::access::make_rw(state->control_done)
        .assign(PluginControlDone{[notify = continuation, done = transfer::move(done), retry](PluginControlReply result) {
          notify->timer_delivered();
          done(result.ok ? retry : -1);
        }});
    resolve_endpoints(transfer::move(request));
  }
  // Service wake is a capability of the mounted review action. It never
  // builds a human command or inherits a channel identity.
  void review_deadline(std::uint64_t generation, int delay, std::function<void(int)> done) const {
    auto found = read_range::first(state->controls.begin(), state->controls.end(), [](auto const* entry) { return entry->second.review_slot != 0; });
    if(found == state->controls.end() || delay < 0) return done(delay);
    auto retry = delay > 0 ? std::min(delay, 250) : 250;
    if(!state->replacement_job.empty() || state->review_pending || state->current || state->control_done) return done(retry);
    auto owner = found->first;
    auto grant = found->second;
    ir::Json request{{"owner", owner}, {"binding", grant.binding}, {"slot", grant.review_slot}, {"operation", "review_due"}};
    auto wire = request.dump();
    auto code = state->host->submit_lane<ControlWork, std::string>(
        {generation, transfer::move(wire)},
        ff_static::bind_once(
            [port = continuation, generation, delay, retry](auto done, PendingControl pending, auto owner, std::string text) {
              port->review_due(generation, delay, retry, std::exchange(done, {}), transfer::move(pending).request, std::exchange(owner, {}),
                               transfer::move(text));
            },
            done, PendingControl{transfer::move(request)}, owner));
    if(code != Enqueue::queued) done(code == Enqueue::full ? retry : -1);
  }
  void deliver_control(PluginControlReply reply) const {
    state->captured.clear();
    lease::access::make_rw(state->preview_terminal).assign(PluginControlDone{});
    auto done = std::exchange(state->control_done, {});
    done(transfer::move(reply));
  }
  // The FF action and the libuv watcher may complete in either order.
  // Retain the command grant until both physical participants have joined.
  template <Join::Event E> void join_control() const {
    static_assert(Join::validate_rulebook());
    auto* loan = &*state->loan;
    if(!loan->phase.dispatch<E>()) loan->failure.emplace(ControlTextFault{"Unexpected text join receipt."});
    if(loan->phase.state() != Join::State::Joined) return;
    auto reply = std::exchange(loan->reply, {});
    if(loan->failure) {
      reply.ok = false;
      reply.text += "\n" + loan->failure->diagnostic;
    }
    state->loan.reset();
    deliver_control(transfer::move(reply));
    state->host->release_continuation();
  }
  void control_finish(PluginControlReply reply) const {
    if(!state->loan) return deliver_control(transfer::move(reply));
    auto* loan = &*state->loan;
    int writer = loan->writer.close(), reader = loan->reader.close();
    if(reader || writer) {
      reply.ok = false;
      reply.text += "\nText socket cleanup failed (" + std::to_string(reader) + "," + std::to_string(writer) + ").";
    }
    lease::access::make_rw(loan->reply).assign(transfer::move(reply));
    join_control<Join::Event::Action>();
  }
  void parsed_control(PluginCommandCall call, std::string wire, bool confirmed) const {
    auto action = ir::Json::parse(wire, nullptr, false);
    if(!action.is_object() || !action.contains("kind") || !action["kind"].is_string() || !action.contains("scope") || !action["scope"].is_string() ||
       !action.contains("args") || !action["args"].is_object() || !action.contains("confirm") || !action["confirm"].is_boolean())
      return control_finish({false, "Plugin command parsing failed."});
    auto result = state->ports.resolve_action({call, action["scope"].get<std::string>(), action["kind"].get<std::string>()});
    auto* grant = std::get_if<PluginActionDeclaration>(&result);
    if(!grant) return control_finish({false, "Plugin action admission refused."});
    if(!confirmed && (grant->require_confirmation || action["confirm"].get<bool>())) {
      auto prompt = "Confirm /" + call.name + " (" + call.owner + ", " + grant->kind + ")?";
      return control_finish({true, transfer::move(prompt), PluginPreparedAction{transfer::move(call), transfer::move(wire)}});
    }
    ir::Json request{
        {"operation", "execute"}, {"owner", call.owner}, {"binding", call.binding_generation}, {"slot", grant->slot}, {"action", transfer::move(action)}};
    resolve_endpoints(transfer::move(request));
  }
  void parsed_control(PluginCommandCall call, std::string wire) const { return parsed_control(transfer::move(call), transfer::move(wire), false); }

  void resolve_endpoints(ir::Json request) const {
    auto* payload = &request["action"];
    if(!payload->contains("text_endpoints")) return execute_control(transfer::move(request));
    auto queries = std::exchange((*payload)["text_endpoints"], nullptr);
    payload->erase("text_endpoints");
    if(!queries.is_array() || queries.empty() || queries.size() > 2 || !state->ports.control_captures.contains(request["owner"].get<std::string>()))
      return control_finish({false, "Plugin endpoint capture refused."});
    std::vector<std::optional<std::string>> names;
    for(auto query = queries.begin(); query != queries.end(); ++query) {
      if(query->is_null()) names.emplace_back();
      else if(auto text = query->get_ptr<std::string const*>(); text && !text->empty() && text->find('\0') == std::string::npos) names.emplace_back(*text);
      else return control_finish({false, "Invalid plugin endpoint query."});
    }
    wire_json::put(&request, "captures", ir::Json::array());
    capture_control(transfer::move(request), transfer::move(names));
  }

  // The command retains its exclusive route across the asynchronous gap
  // between parse and execute. Each observation also holds a shutdown ticket.
  void capture_control(ir::Json request, std::vector<std::optional<std::string>> names) const {
    if(names.empty()) return execute_control(transfer::move(request));
    auto capture = state->ports.control_captures.find(request["owner"].get<std::string>());
    if(capture == state->ports.control_captures.end() || !state->host->reserve_continuation())
      return control_finish({false, "Plugin endpoint capture closed."});
    auto name = std::exchange(names.front(), std::nullopt);
    names.erase(names.begin());
    auto expected = name;
    auto code = capture->second(transfer::move(name), ff_static::bind_once(
                                                          [port = continuation](PendingControl pending, auto names, auto expected, ControlTextResult result) {
                                                            port->captured_control(transfer::move(pending).request, std::exchange(names, {}),
                                                                                   std::exchange(expected, std::nullopt), transfer::move(result));
                                                            port->release_continuation();
                                                          },
                                                          PendingControl{transfer::move(request)}, transfer::move(names), transfer::move(expected)));
    if(code != Enqueue::queued) {
      control_finish({false, "Plugin endpoint capture not submitted (" + std::to_string(static_cast<int>(code)) + ")."});
      state->host->release_continuation();
    }
  }
  void captured_control(ir::Json request, std::vector<std::optional<std::string>> names, std::optional<std::string> expected, ControlTextResult result) const {
    if(std::holds_alternative<ControlTextFault>(result)) return control_finish({false, std::get<ControlTextFault>(transfer::move(result)).diagnostic});
    if(std::holds_alternative<ControlTextMissing>(result) && (request["action"].contains("text_run") || request["action"].contains("review_request")))
      return control_finish({false, "Requested model endpoint unavailable. No generation was submitted."});
    if(std::holds_alternative<ControlTextEndpoint>(result)) {
      auto endpoint = std::get<ControlTextEndpoint>(transfer::move(result));
      auto binding = std::exchange(endpoint.binding, {});
      if((expected && *expected != binding.endpoint) ||
         (!state->captured.empty() && (binding.owner != state->captured.front().owner || binding.generation != state->captured.front().generation)))
        return control_finish({false, "Model catalogue changed during endpoint capture."});
      request["captures"].push_back(ir::Json::array({binding.endpoint, transfer::move(endpoint).metadata}));
      state->captured.push_back(transfer::move(binding));
    }
    capture_control(transfer::move(request), transfer::move(names));
  }
  void review_settled() const {
    state->review_pending = false;
    if(state->host->deadline_changed_) state->host->deadline_changed_(true);
    state->host->release_continuation();
  }
  void end_review(ir::Json request, std::optional<ControlTextFault> failure) const {
    if(!failure) return review_settled();
    wire_json::put(&request, "review_failure", transfer::move(failure).value().diagnostic);
    auto queued = state->host->submit_lane<ControlWork, std::string>({state->host->generation(), request.dump()}, [port = continuation](std::string wire) {
      if(wire.empty()) std::fputs("Review failure recording unconfirmed.\n", stderr);
      port->review_settled();
    });
    if(queued != Enqueue::queued) {
      std::fputs("Review failure recording unavailable.\n", stderr);
      state->review_pending = false;
      state->host->release_continuation();
    }
  }
  bool can_start_review() const { return !state->control_done && !state->loan && state->review_pending; }
  void review_delivered(PluginControlReply result, ControlReviewReturn send) const {
    auto value = std::exchange(state->review_reply, std::nullopt);
    if(!result.ok || !value) return send(ControlTextFault{result.text.empty() ? "Review receipt unavailable" : transfer::move(result).text});
    send(transfer::move(value).value());
  }
  void start_review(ir::Json request, std::vector<model::replay::CatalogBinding> bindings, std::string profile, ControlReviewReturn send) const {
    lease::access::make_rw(state->captured).assign(transfer::move(bindings));
    wire_json::put(&request["action"], "text_run", true);
    wire_json::put(&request, "review_profile", transfer::move(profile));
    lease::access::make_rw(state->control_done)
        .assign(PluginControlDone{ff_static::bind_once(
            [port = continuation](auto send, PluginControlReply result) { port->review_delivered(transfer::move(result), std::exchange(send, {})); },
            transfer::move(send))});
    execute_control(transfer::move(request));
  }
  void schedule_review(ir::Json request, ir::Json reservation) const {
    auto schedule = state->ports.control_reviews.find(request["owner"].get<std::string>());
    if(schedule == state->ports.control_reviews.end() || state->review_pending || !reservation.is_object())
      return control_finish({false, "Review reservation refused."});
    for(auto key : {"run", "source", "stamp"})
      if(!reservation.contains(key) || !reservation[key].is_string() || reservation[key].get_ref<std::string const&>().empty())
        return control_finish({false, "Invalid review reservation."});
    if(!state->host->reserve_continuation()) return control_finish({false, "Review host closing."});
    state->review_pending = true;
    wire_json::put(&request, "reservation", reservation);
    auto run = reservation["run"].get<std::string>();
    auto settle = ff_static::bind_once(
        [port = continuation](PendingControl pending, std::optional<ControlTextFault> failure) {
          port->end_review(transfer::move(pending).request, transfer::move(failure));
        },
        PendingControl{request});
    // A busy watcher can retry admission. Keep its inputs until the
    // review was accepted, then transfer the bindings exactly once.
    struct ReviewStart {
      lease::access::shared_access<Management const> port;
      ir::Json request;
      std::vector<model::replay::CatalogBinding> bindings;
      Enqueue operator()(std::string profile, ControlReviewReturn send) {
        if(!port->can_start_review()) return Enqueue::full;
        port->start_review(std::exchange(request, ir::Json{}), std::exchange(bindings, {}), transfer::move(profile), transfer::move(send));
        return Enqueue::queued;
      }
    };
    auto code = schedule->second.schedule(run, reservation["source"].get<std::string>(),
                                          ReviewStart{continuation, transfer::move(request), std::exchange(state->captured, {})}, settle);
    if(code != Enqueue::queued) {
      settle(ControlTextFault{"Review maintenance was not scheduled."});
      return control_finish({false, "Review maintenance was not scheduled."});
    }
    control_finish({true, ir::Json{{"status", "started"}, {"run_id", run}}.dump()});
  }
  void watcher_done(std::optional<ControlTextFault> failure) const {
    if(failure) state->loan->failure.emplace(transfer::move(failure).value());
    else state->loan->failure.reset();
    join_control<Join::Event::Watcher>();
  }
  void executed_control(bool reserve, bool allow_wake, bool review, ir::Json request, std::string wire) const {
    auto response = ir::Json::parse(wire, nullptr, false);
    if(response.is_object() && response.contains("text_failure")) {
      auto failure = response.find("text_failure");
      if(!failure->is_object() || !failure->contains("submission") || !failure->contains("kind") || !failure->contains("diagnostic") ||
         !(*failure)["submission"].is_string() || !(*failure)["kind"].is_string() || !(*failure)["diagnostic"].is_string())
        return control_finish({false, "Invalid plugin text failure receipt."});
      auto text = "Plugin text invocation failed (" + (*failure)["submission"].get<std::string>() + ", " + (*failure)["kind"].get<std::string>() +
                  "): " + (*failure)["diagnostic"].get<std::string>();
      if(text.find('\0') != std::string::npos) return control_finish({false, "Invalid plugin text failure diagnostic."});
      return control_finish({false, transfer::move(text)});
    }
    if(allow_wake && response.is_object() && response.contains("deadline_changed") && response["deadline_changed"] == true && state->host->deadline_changed_)
      state->host->deadline_changed_(true);
    if(reserve && response.is_object() && response.contains("reservation"))
      return schedule_review(transfer::move(request), std::exchange(response["reservation"], nullptr));
    if(review && response.is_object() && response.contains("evidence")) {
      auto evidence = response.find("evidence");
      if(evidence->is_null()) state->review_reply.emplace(ControlReviewUnchanged{});
      else {
        if(!evidence->is_object() || !evidence->contains("cursor") || !(*evidence)["cursor"].is_number_unsigned())
          return control_finish({false, "Invalid review evidence->"});
        for(auto key : {"candidate", "report", "before", "after"})
          if(!evidence->contains(key) || !(*evidence)[key].is_string()) return control_finish({false, "Malformed review evidence->"});
        state->review_reply.emplace(ControlReviewEvidence{(*evidence)["candidate"].get<std::string>(), (*evidence)["report"].get<std::string>(),
                                                          (*evidence)["before"].get<std::string>(), (*evidence)["after"].get<std::string>(),
                                                          (*evidence)["cursor"].get<std::uint64_t>()});
      }
      return control_finish({true, {}});
    }
    if(!response.is_object() || !response.contains("replies") || !response["replies"].is_array()) return control_finish({false, "Plugin action failed."});
    std::string text;
    auto rows = response.find("replies");
    for(auto row = rows->begin(); row != rows->end(); ++row) {
      if(!row->is_string() || row->get_ptr<std::string const*>()->find('\0') != std::string::npos) return control_finish({false, "Invalid plugin reply."});
      if(!text.empty()) text += '\n';
      text += *row->get_ptr<std::string const*>();
    }
    control_finish({true, transfer::move(text)});
  }
  void execute_control(ir::Json request) const {
    const bool reserve = request["action"].contains("review_request") && !request.contains("reservation");
    if(reserve && (state->review_pending || state->captured.empty() || !state->ports.control_reviews.contains(request["owner"].get<std::string>()) ||
                   request["action"].contains("text_run")))
      return control_finish({false, "Review scheduling unavailable."});
    if(request["action"].contains("text_run")) {
      auto open = state->ports.control_text.find(request["owner"].get<std::string>());
      if(request["action"]["text_run"] != true || open == state->ports.control_text.end() || state->captured.empty() || state->loan)
        return control_finish({false, "Plugin text access refused."});
      std::array<unsigned char, 16> bytes{};
      if(RAND_bytes(bytes.data(), bytes.size()) != 1) return control_finish({false, "Text session identity unavailable."});
      std::string token;
      constexpr char hex[] = "0123456789abcdef";
      for(auto byte : bytes) {
        token += hex[byte >> 4];
        token += hex[byte & 15];
      }
      uv_os_sock_t pair[2];
      if(int code = uv_socketpair(SOCK_STREAM, 0, pair, UV_NONBLOCK_PIPE, UV_NONBLOCK_PIPE))
        return control_finish({false, "Text socket unavailable (" + std::to_string(code) + ")."});
      TextLoan loan{persistence::Descriptor(pair[0]), persistence::Descriptor(pair[1])};
      if(!state->host->reserve_continuation()) return control_finish({false, "Text session closed."});
      wire_json::put(&request, "text_loan", ir::Json::array({token, loan.reader.get(), loan.writer.get()}));
      state->loan.emplace(transfer::move(loan));
      auto code = open->second({state->loan->reader.get(), transfer::move(token), std::exchange(state->captured, {}), request.contains("review_profile")},
                               [port = continuation](std::optional<ControlTextFault> failure) { port->watcher_done(transfer::move(failure)); });
      if(code) {
        state->loan.reset();
        control_finish({false, "Text session was not submitted (" + std::to_string(code) + ")."});
        state->host->release_continuation();
        return;
      }
    }
    auto input = request.dump();
    const bool allow_wake = state->ports.control_reviews.contains(request["owner"].get<std::string>());
    const bool review = request.contains("review_profile");
    auto admitted = state->host->submit_lane<ControlWork, std::string>(
        {state->host->generation(), transfer::move(input)}, ff_static::bind_once(
                                                                [port = continuation, reserve, allow_wake, review](PendingControl pending, std::string wire) {
                                                                  port->executed_control(reserve, allow_wake, review, transfer::move(pending).request,
                                                                                         transfer::move(wire));
                                                                },
                                                                PendingControl{reserve ? transfer::move(request) : ir::Json{}}));
    if(admitted != Enqueue::queued) return control_finish({false, "Plugin action was not submitted."});
    // The background preview retains the grant and text loan until both
    // participants join. Publish its start only after actual FF admission.
    if(state->preview_terminal) {
      auto started = std::exchange(state->control_done, {});
      lease::access::make_rw(state->control_done)
          .assign(PluginControlDone{ff_static::bind_once(
              [port = continuation](auto done, PluginControlReply result) {
                port->timer_delivered();
                done(transfer::move(result));
              },
              std::exchange(state->preview_terminal, {}))});
      state->timer_control = true;
      started({true, {}});
    }
  }
  std::vector<graph::Node> nodes() const {
    std::vector<graph::Node> values;
    for(auto item = state->entries.begin(); item != state->entries.end(); ++item) {
      auto const* entry = &item->second;
      if(entry->channel_version.empty()) values.push_back({item->first, entry->dependencies, {}, entry->attached || !entry->cleanup_error.empty()});
    }
    return values;
  }
  bool configure_dependencies() const {
    auto order = graph::plan({nodes(), graph::Topological{}});
    if(order.code != graph::Code::ok) return false;
    lease::access::make_rw(state->order).assign(transfer::move(order).values);
    for(auto id : state->order) {
      auto* entry = &state->entries.find(id)->second;
      if(!entry->enabled) continue;
      for(auto dependency : entry->dependencies)
        if(!state->entries.contains(dependency) || !state->entries.find(dependency)->second.attached) entry->suspended_by.insert(dependency);
      entry->attached = entry->attached && entry->suspended_by.empty();
      if(entry->attached) entry->mount_generation = state->host->generation();
    }
    for(auto it = state->pending.cbegin(); it != state->pending.cend(); ++it) { stdio::line(stderr, {"plugin ", it->c_str(), " initial pending"}); }
    return true;
  }
  bool available(std::string id) const {
    auto it = state->entries.find(id);
    return it != state->entries.end() && it->second.cleanup_error.empty() && !state->unconfirmed.contains(id);
  }
  void finish(bool ok) const {
    auto tx = std::exchange(state->current, std::nullopt).value();
    auto* entry = &state->entries.find(tx.id)->second;
    if(state->groups.contains(tx.id)) {
      if(ok && !tx.reconciliation_only) state->failed_withdrawals.erase(tx.id);
      else if(tx.unloaded && !entry->attached) state->failed_withdrawals.insert(tx.id);
    }
    tx.finish({ok, tx.changed, tx.unloaded, entry->attached, entry->channel_version.empty() ? state->host->generation() : entry->channel_revision,
               std::exchange(tx.error, {}), entry->enabled, tx.write_unknown, tx.reconciliation_only});
  }
  void failure(std::string error) const {
    state->current->error.assign(transfer::move(error));
    finish(false);
  }
  void child_done(Status status) const {
    auto* tx = &*state->current;
    if(!tx->parent) return finish(status == Status::ok);
    auto step = std::exchange(tx->parent, std::nullopt).value();
    manage(tx->management.settle({step.ticket, step.sequence, step.action, transfer::move(step).target, pa::CallbackReceipt{status, tx->error}}));
  }
  struct PreferenceReply {
    pd::Status status{};
    std::optional<bool> observed{};
    int read_error = 0;
  };
  struct Preference {
    std::string database, id;
    std::optional<bool> desired;
    bool default_enabled;
    std::string bundle_version;
    pd::Owner::BundleKind kind;
    PreferenceReply apply() const;
  };
  void preference_result(PreferenceReply reply) const {
    auto* tx = &*state->current;
    auto* entry = &state->entries.find(tx->id)->second;
    auto status = reply.status;
    if(tx->reconciliation_only || status.extent == pd::Extent::unknown || (status.ok() && status.extent != pd::Extent::committed)) {
      if(!tx->reconciliation_only)
        tx->error.assign("Plugin preference commit unconfirmed (SQLite " + std::to_string(status.system) + ", cleanup " + std::to_string(status.cleanup) +
                         ").");
      if(!reply.observed) {
        auto done = std::exchange(tx->finish, {});
        auto diagnostic = tx->error + " Preference read failed (SQLite " + std::to_string(reply.read_error) + "). The next request will only recheck storage.";
        ToolPluginReceipt receipt{false,
                                  tx->changed,
                                  tx->unloaded,
                                  entry->attached,
                                  entry->channel_version.empty() ? state->host->generation() : entry->channel_revision,
                                  transfer::move(diagnostic),
                                  entry->enabled,
                                  true,
                                  tx->reconciliation_only};
        auto id = tx->id;
        state->unconfirmed.emplace(transfer::move(id), std::exchange(state->current, std::nullopt).value());
        return done(transfer::move(receipt));
      }
      auto step = std::exchange(tx->parent, std::nullopt).value();
      auto settled = tx->management.settle({step.ticket, step.sequence, step.action, transfer::move(step).target, pm::WriteObserved{*reply.observed}});
      if(settled.code != Code::ok || settled.detail.result != pm::Result::write_unconfirmed) return failure("Plugin preference observation rejected");
      entry->enabled = *reply.observed;
      tx->write_unknown = !tx->reconciliation_only;
      tx->error += " " + settled.diagnostic;
      if(tx->reconciliation_only) tx->error += " Requested action not submitted.";
      return manage(transfer::move(settled));
    }
    auto step = std::exchange(tx->parent, std::nullopt).value();
    if(!status.ok()) {
      tx->error.assign("Plugin preference write failed (SQLite " + std::to_string(status.system) + ", cleanup " + std::to_string(status.cleanup) + ").");
      return manage(tx->management.settle({step.ticket, step.sequence, step.action, transfer::move(step).target, pm::WriteRejected{tx->error}}));
    }
    entry->enabled = step.action == pm::Action::commit_enable;
    tx->changed = true;
    manage(tx->management.settle({step.ticket, step.sequence, step.action, transfer::move(step).target, pm::Fact{true}}));
  }
  void submit_preference(std::optional<bool> desired) const {
    auto* tx = &*state->current;
    auto* entry = &state->entries.find(tx->id)->second;
    auto code = state->host->submit_lane<Preference, PreferenceReply>(
        {state->database, tx->id, desired, entry->default_enabled,
         entry->source == pm::Source::third_party ? (entry->community_version.empty() ? entry->channel_version : entry->community_version) : std::string{},
         entry->community_version.empty() ? pd::Owner::BundleKind::channel : pd::Owner::BundleKind::observer},
        [port = continuation](PreferenceReply reply) { port->preference_result(transfer::move(reply)); });
    if(code != Enqueue::queued) preference_result({{pd::Code::unavailable}, {}, SQLITE_ABORT});
  }
  void manage(pm::Step step) const {
    auto* tx = &*state->current;
    if(step.code != Code::ok) return failure("plugin management receipt rejected");
    tx->parent.emplace(step);
    switch(step.action) {
    case pm::Action::done:
      if(tx->management.close(step.ticket) != Code::ok) return failure("plugin management close rejected");
      if(step.detail.result == pm::Result::disabled) tx->error.assign("Plugin is disabled. Enable it before attaching.");
      return finish(step.status == Status::ok);
    case pm::Action::stage_enable:
    case pm::Action::restore_enable:
      tx->enabling = step.action == pm::Action::stage_enable;
      return manage(tx->management.settle({step.ticket, step.sequence, step.action, transfer::move(step).target, pm::Fact{true}}));
    case pm::Action::commit_enable:
    case pm::Action::disable_write:
      return submit_preference(step.action == pm::Action::commit_enable);
    case pm::Action::detach:
      return withdraw();
    case pm::Action::attach:
      if(!state->entries.find(tx->id)->second.channel_version.empty()) return channel_action(ToolPluginAction::attach);
      return mount(start_mount(tx->id));
    default:
      return failure("unexpected plugin preference operation");
    }
  }
  pa::Step start_mount(std::string id) const {
    auto* tx = &*state->current;
    auto* entry = &state->entries.find(id)->second;
    tx->path.push_back({id, {}});
    return tx->attachment.begin({++tx->correlation, transfer::move(id), false, false, true, entry->dependencies});
  }
  pa::Step mount_receipt(pa::Payload payload) const {
    auto* tx = &*state->current;
    auto step = std::exchange(tx->path.back().step, std::nullopt).value();
    return tx->attachment.settle({step.ticket, step.sequence, step.action, transfer::move(step).target, transfer::move(payload)});
  }
  // Each frame is an existing Jacquard attachment attempt. Only a
  // physical publication suspends this traversal on the FF lane.
  void mount(pa::Step first) const {
    auto* tx = &*state->current;
    std::optional<pa::Step> next{transfer::move(first)};
    for(;;) {
      if(!next || next->code != Code::ok || tx->path.empty()) return failure("plugin attachment receipt rejected");
      auto* frame = &tx->path.back();
      // Retain the exact target while a dependency is on top of this frame.
      auto* step = &frame->step.emplace(std::exchange(next, std::nullopt).value());
      auto found = state->entries.find(step->target);
      switch(step->action) {
      case pa::Action::probe_dependency: {
        bool allowed = available(step->target);
        bool enabled = allowed && (found->second.enabled || (step->target == tx->id && tx->enabling));
        next.emplace(mount_receipt(pa::DependencyFacts{allowed, enabled, allowed && found->second.attached, false}));
        break;
      }
      case pa::Action::attach_dependency:
      case pa::Action::attach_restore:
        if(!available(step->target)) {
          next.emplace(mount_receipt(pa::CallbackReceipt{Status::error, "Dependent requires reconciliation: " + step->target}));
          break;
        }
        next.emplace(start_mount(step->target));
        break;
      case pa::Action::blockers: {
        pa::Names missing;
        for(auto dep : found->second.dependencies)
          if(!available(dep) || !state->entries.find(dep)->second.attached) missing.values.push_back(dep);
        next.emplace(mount_receipt(transfer::move(missing)));
        break;
      }
      case pa::Action::attach_self:
        tx->target.assign(frame->id);
        tx->error.clear();
        return stage(true);
      case pa::Action::list_restore: {
        pa::Names names;
        for(auto id : state->order)
          if(state->entries.find(id)->second.suspended_by.contains(frame->id)) {
            if(state->pending.contains(id)) state->entries.at(id).suspended_by.erase(frame->id);
            else if(state->entries.at(id).load_error.empty()) names.values.push_back(id);
          }
        next.emplace(mount_receipt(transfer::move(names)));
        break;
      }
      case pa::Action::probe_restore:
        next.emplace(mount_receipt(pa::RestoreFacts{found != state->entries.end(), found != state->entries.end() && found->second.enabled}));
        break;
      case pa::Action::clear_suspension: {
        auto* entry = &found->second;
        // A second upstream can disappear while this member is already suspended.
        bool ready = entry->suspended_by.erase(frame->id) && entry->suspended_by.empty() && !entry->attached;
        if(ready) {
          for(auto dep : entry->dependencies)
            if(auto found = state->entries.find(dep); found == state->entries.end() || !found->second.attached) entry->suspended_by.insert(dep);
          ready = entry->suspended_by.empty() &&
                  !read_range::any(tx->path.begin(), tx->path.end(), [id = std::string_view(step->target)](auto const* parent) { return parent->id == id; });
          if(ready && !available(step->target)) entry->suspended_by.insert(frame->id);
        }
        next.emplace(mount_receipt(pa::Cleared{ready}));
        break;
      }
      case pa::Action::done: {
        if(step->ticket && tx->attachment.close(step->ticket) != Code::ok) return failure("plugin attachment close rejected");
        auto status = step->status;
        auto detail = step->diagnostic.empty() ? std::exchange(tx->error, {}) : std::exchange(step->diagnostic, {});
        tx->path.pop_back();
        if(tx->path.empty()) {
          tx->error.assign(transfer::move(detail));
          return child_done(status);
        }
        tx->error.clear();
        next.emplace(mount_receipt(pa::CallbackReceipt{status, transfer::move(detail)}));
        break;
      }
      }
    }
  }
  void channel_table(std::uint64_t base, bool ok, ToolBindingOutcome outcome) const {
    auto* tx = &*state->current;
    auto* table = std::get_if<ToolFacetManifest>(&outcome);
    if(!table || table->generation != tx->candidate || !table->groups.empty() || state->host->generation() != base) {
      if(table) release_view(tx->id, tx->candidate);
      auto* reason = std::get_if<std::string>(&outcome);
      tx->error += reason ? *reason : "channel tool catalogue generation mismatch";
      return child_done(Status::error);
    }
    auto error = state->host->publish_routes(base, std::get<ToolFacetManifest>(transfer::move(outcome)),
                                             [owner = continuation, id = tx->id](std::uint64_t old) { owner->release_view(id, old); });
    if(error) {
      release_view(tx->id, tx->candidate);
      tx->error += error->diagnostic;
      return child_done(Status::error);
    }
    child_done(ok ? Status::ok : Status::error);
  }
  void channel_changed(ToolPluginReceipt receipt) const {
    auto* tx = &*state->current;
    auto* entry = &state->entries.find(tx->id)->second;
    if(receipt.generation) {
      entry->attached = receipt.attached;
      if(receipt.ok && receipt.attached) entry->load_error.clear();
      else if(!receipt.ok && !receipt.attached) entry->load_error.assign(receipt.diagnostic);
      entry->channel_revision = receipt.generation;
    }
    tx->changed |= receipt.changed;
    tx->unloaded |= receipt.logical_unload_committed;
    tx->error.assign(std::exchange(receipt.diagnostic, {}));
    if(!receipt.generation || !state->composites.contains(tx->id) || !(receipt.changed || receipt.logical_unload_committed || receipt.ok))
      return child_done(receipt.ok ? Status::ok : Status::error);
    // One lifecycle action owns both interfaces. The physical receipt is
    // authoritative even if publishing its catalogue subsequently fails.
    auto base = state->host->generation();
    state->issued = std::max(state->issued, base);
    if(state->issued == std::numeric_limits<std::uint64_t>::max()) {
      tx->error += "plugin generation exhausted";
      return child_done(Status::error);
    }
    tx->target.assign(tx->id);
    tx->candidate = ++state->issued;
    auto code = state->host->submit_binding(
        ToolBindingChange{base, tx->candidate, "channel:" + tx->id, entry->attached},
        [owner = continuation, base, ok = receipt.ok](ToolBindingOutcome outcome) { owner->channel_table(base, ok, transfer::move(outcome)); });
    if(code != Enqueue::queued) channel_table(base, false, std::string("channel tool catalogue not submitted"));
  }
  void channel_action(ToolPluginAction action) const {
    if(state->current->first_publication) {
      auto receipt = state->ports.channels.initial(state->current->id);
      if(!receipt) return failure("Channel registration no longer available");
      return channel_changed(transfer::move(receipt).value());
    }
    state->ports.channels.change(state->current->id, action,
                                 [owner = continuation](ToolPluginReceipt receipt) { owner->channel_changed(transfer::move(receipt)); });
  }
  void withdraw() const {
    if(!state->entries.find(state->current->id)->second.channel_version.empty()) return channel_action(ToolPluginAction::detach);
    auto* tx = &*state->current;
    batch(tx->batch.begin({1, pb::Mode::detach, tx->id, true, nodes()}));
  }
  void batch(pb::Step first) const {
    auto* tx = &*state->current;
    if(first.code != pb::Code::ok) return failure("plugin retirement order rejected");
    bool suspend = first.action == pb::Action::suspend;
    if(suspend && available(first.target)) state->entries.find(first.target)->second.suspended_by.insert(tx->id);
    auto step = suspend ? tx->batch.settle({first.ticket, first.sequence, first.action, transfer::move(first).target, pb::Completed{}}) : transfer::move(first);
    if(step.code != pb::Code::ok) return failure("plugin suspension receipt rejected");
    if(step.action == pb::Action::done) {
      if(tx->batch.close(step.ticket) != pb::Code::ok) return failure("plugin retirement batch close rejected");
      if(!step.blocked_by.empty()) tx->error.assign("Blocked by " + step.blocked_by + ": " + step.diagnostic);
      return child_done(step.status);
    }
    if(step.action != pb::Action::detach) return failure("unexpected plugin retirement operation");
    if(!available(step.target))
      return batch(tx->batch.settle(
          {step.ticket, step.sequence, step.action, transfer::move(step).target, pa::CallbackReceipt{Status::error, "Plugin requires reconciliation"}}));
    tx->target.assign(step.target);
    tx->detaching.emplace(transfer::move(step));
    bool active = state->entries.find(tx->target)->second.attached;
    retire(tx->retirement.begin({1, tx->target, active ? pr::Member::generation : pr::Member::vacant, active ? state->host->generation() : 0, true, false}));
  }
  void retired(pr::Payload payload) const {
    auto* tx = &*state->current;
    auto step = std::exchange(tx->retiring, std::nullopt).value();
    retire(tx->retirement.settle({step.ticket, step.sequence, step.action, transfer::move(step).target, transfer::move(payload)}));
  }
  void retire(pr::Step step) const {
    if(step.code != Code::ok) return failure("plugin retirement receipt rejected");
    auto* tx = &*state->current;
    auto* entry = &state->entries.find(tx->target)->second;
    tx->retiring.emplace(step);
    switch(step.action) {
    case pr::Action::preflight:
      if(entry->attached && state->probes.contains(tx->target)) return probe_idle();
      break;
    case pr::Action::resume:
    case pr::Action::publish_attached_error:
    case pr::Action::publish_cleanup_failed:
    case pr::Action::finalize:
      break;
    case pr::Action::withdraw:
      return stage(false);
    case pr::Action::commit:
      return publish(false);
    case pr::Action::mark_detached:
      entry->attached = false;
      entry->mount_generation = 0;
      break;
    case pr::Action::cleanup:
      return release(step.detail.membership, false, false);
    case pr::Action::retain_failure:
      entry->cleanup_error.assign(tx->error);
      break;
    case pr::Action::done:
      if(tx->retirement.close(step.ticket) != Code::ok) return failure("plugin retirement close rejected");
      if(entry->attached) entry->suspended_by.erase(tx->id);
      return batch(
          tx->batch.settle({tx->detaching->ticket, tx->detaching->sequence, tx->detaching->action, tx->target, pa::CallbackReceipt{step.status, tx->error}}));
    }
    retired(pa::CallbackReceipt{Status::ok, {}});
  }
  void staged(bool attach, Status status) const {
    auto* tx = &*state->current;
    if(tx->refresh || tx->replacing) return finish(status == Status::ok);
    pa::CallbackReceipt receipt{status, tx->error};
    if(!attach) return retired(transfer::move(receipt));
    mount(mount_receipt(transfer::move(receipt)));
  }
  void stage(bool attach) const {
    auto* tx = &*state->current;
    auto base = state->host->generation();
    state->issued = std::max(state->issued, base);
    if(state->issued == std::numeric_limits<std::uint64_t>::max()) {
      tx->error.assign("plugin generation exhausted");
      return staged(attach, Status::error);
    }
    tx->candidate = ++state->issued;
    auto prefix = state->entries.find(tx->target)->second.source == pm::Source::third_party ? "pal.community." : "pal.plugins_builtin.";
    auto code = state->host->submit_binding(
        ToolBindingChange{base, tx->candidate, prefix + tx->target + ".native_tools", attach, attach && tx->enabling && tx->id == tx->target, tx->refresh,
                          state->entries.find(tx->target)->second.discovered, tx->replacing},
        [port = continuation, attach, base](ToolBindingOutcome result) { port->on_stage(attach, base, transfer::move(result)); });
    if(code != Enqueue::queued)
      on_stage(attach, base,
               std::string(code == Enqueue::full ? "Execution busy. Settle outstanding calls before switching." : "plugin staging not submitted"));
  }
  void on_stage(bool attach, std::uint64_t base, ToolBindingOutcome result) const {
    auto* tx = &*state->current;
    if(std::holds_alternative<std::string>(result)) {
      tx->error.assign(std::get<std::string>(transfer::move(result)));
      return staged(attach, Status::error);
    }
    auto* candidate = std::get_if<ToolFacetManifest>(&result);
    if(!candidate || candidate->generation != tx->candidate || state->host->generation() != base) {
      tx->error.assign("plugin staging generation mismatch");
      return release(tx->candidate, attach, true);
    }
    if(state->groups.contains(tx->target)) {
      auto* offer = candidate->groups.size() == 1 ? &candidate->groups.front() : nullptr;
      if(!offer || offer->id != tx->target || attach != !offer->offered.empty() || (attach && !candidate->idle_probes.contains(tx->target)) ||
         (!attach && !tx->idle_confirmed)) {
        tx->error.assign("Missing execution provider declaration or idle proof");
        return release(tx->candidate, attach, true);
      }
      // The builtin owns no persistent jobs. Its calls and custody have
      // already drained under the owner-loop admission fence.
      auto ticket = state->groups.at(tx->target).prepare(tx->candidate, std::exchange(offer->offered, {}), false);
      if(!ticket) {
        tx->error.assign("Execution provider contract mismatch. Verify the installed package before retrying.");
        return release(tx->candidate, attach, true);
      }
      tx->switch_ticket.emplace(*ticket);
    } else if(!candidate->groups.empty()) {
      tx->error.assign("Unrelated execution provider change");
      return release(tx->candidate, attach, true);
    }
    tx->verified_version.assign(std::exchange(candidate->repaired_version, {}));
    tx->staged.emplace(std::get<ToolFacetManifest>(transfer::move(result)));
    if(attach) return publish(true);
    staged(false, Status::ok);
  }
  void view_released(std::uint64_t old, std::string id, ToolBindingOutcome result) const {
    auto* receipt = std::get_if<ToolBindingReleased>(&result);
    if(receipt && receipt->generation == old) return;
    auto* detail = std::get_if<std::string>(&result);
    auto* error = &state->entries.find(id)->second.cleanup_error;
    if(!error->empty()) *error += "; ";
    *error += detail ? *detail : "catalogue retirement receipt mismatch";
    std::fputs("tool catalogue retirement failed, provider requires reconciliation\n", stderr);
  }
  void release_view(std::string id, std::uint64_t old) const {
    auto settled = [port = continuation, old, id = transfer::move(id)](ToolBindingOutcome result) { port->view_released(old, id, transfer::move(result)); };
    if(state->host->submit_binding(ToolBindingRelease{old}, settled) != Enqueue::queued) settled(std::string("catalogue retirement not submitted"));
  }
  void publish(bool attach) const {
    auto* tx = &*state->current;
    if(tx->refresh) {
      // A sibling delivery can pin the old table until this batch completes.
      // The provider stays mounted. Its obsolete view drains independently.
      auto error = state->host->publish_routes(state->host->generation(), std::exchange(tx->staged, std::nullopt).value(),
                                               [port = continuation, id = tx->id](std::uint64_t old) { port->release_view(id, old); });
      if(error) {
        tx->error.assign(transfer::move(error).value().diagnostic);
        return release(tx->candidate, true, true);
      }
      tx->changed = true;
      auto* entry = &state->entries.find(tx->id)->second;
      tx->error.assign(entry->cleanup_error);
      return finish(tx->error.empty());
    }
    auto error = state->host->publish_routes(state->host->generation(), std::exchange(tx->staged, std::nullopt).value(),
                                             [port = continuation, attach](std::uint64_t old) { port->published(attach, old); });
    if(error) {
      tx->error.assign(transfer::move(error).value().diagnostic);
      if(tx->switch_ticket && !state->groups.at(tx->target).reject(*tx->switch_ticket)) tx->error += "; provider rollback refused";
      tx->switch_ticket.reset();
      return release(tx->candidate, attach, true);
    }
  }
  void published(bool attach, std::uint64_t old) const {
    auto* tx = &*state->current;
    tx->changed = true;
    if(!attach) {
      tx->unloaded = tx->id == tx->target;
      return staged(false, Status::ok);
    }
    auto* entry = &state->entries.find(tx->target)->second;
    entry->attached = true;
    entry->mount_generation = tx->candidate;
    if(tx->replacing) tx->unloaded = true;
    state->reported.erase(tx->target);
    entry->load_error.clear();
    if(entry->source == pm::Source::third_party && entry->community_version.empty() && !tx->verified_version.empty()) {
      entry->community_version.assign(tx->verified_version);
      entry->repaired_version.assign(tx->verified_version);
    }
    entry->suspended_by.clear();
    release(old, true, false);
  }
  void release(std::uint64_t id, bool attach, bool rollback) const {
    auto code = state->host->submit_binding(ToolBindingRelease{id}, [port = continuation, id, attach, rollback](ToolBindingOutcome result) {
      port->released(id, attach, rollback, transfer::move(result));
    });
    if(code != Enqueue::queued) released(id, attach, rollback, std::string("plugin cleanup not submitted"));
  }
  void released(std::uint64_t id, bool attach, bool rollback, ToolBindingOutcome result) const {
    auto* tx = &*state->current;
    auto* receipt = std::get_if<ToolBindingReleased>(&result);
    bool ok = receipt && receipt->generation == id;
    if(!ok) {
      if(!tx->error.empty()) tx->error += "; ";
      auto* error = std::get_if<std::string>(&result);
      tx->error += error ? *error : "plugin cleanup receipt mismatch";
      state->entries.find(tx->target)->second.cleanup_error.assign(tx->error);
    }
    if(attach || rollback) return staged(attach, ok && !rollback ? Status::ok : Status::error);
    pr::Errors errors;
    if(!ok) errors.values.push_back(tx->error);
    retired(transfer::move(errors));
  }
  // A fresh view of the same attachment borrows its callbacks and cleanup.
  // Publish with the same validation and generation drain as a new mount.
  void refresh(std::string id, std::uint64_t base, Finish done) const {
    auto found = state->entries.find(id);
    if(!state->replacement_job.empty() || state->current || state->review_pending || state->control_done || base != state->host->generation() ||
       !available(id) || !found->second.attached || !found->second.channel_version.empty()) {
      ToolPluginReceipt refused{};
      refused.diagnostic.assign("tool catalogue refresh unavailable or stale");
      return done(transfer::move(refused));
    }
    auto* tx = &state->current.emplace();
    tx->refresh = true;
    tx->id.assign(id);
    tx->target.assign(transfer::move(id));
    lease::access::make_rw(tx->finish).assign(transfer::move(done));
    stage(true);
  }
  void reload_checked(std::uint64_t generation, ToolBindingOutcome result) const {
    if(auto* reason = std::get_if<std::string>(&result)) return failure(std::exchange(*reason, {}));
    auto* proof = std::get_if<ToolBindingIdle>(&result);
    if(!proof || proof->generation != generation || generation != state->host->generation()) return failure("Stale reload validation");
    auto* tx = &*state->current;
    auto* entry = &state->entries.at(tx->id);
    if(proof->stage_replacement) {
      tx->replacing = true;
      tx->target.assign(tx->id);
      return stage(true);
    }
    manage(tx->management.begin(
        {1,
         pm::Mode::reload,
         tx->id,
         {entry->source, false, entry->enabled, entry->attached, entry->attached, false, !entry->enabled, entry->source == pm::Source::third_party}}));
  }
  bool repair_slot(std::string id) const {
    auto it = state->entries.find(id);
    return it != state->entries.end() && it->second.source == pm::Source::third_party && it->second.channel_version.empty() &&
           it->second.community_version.empty() && !it->second.attached;
  }
  bool channel_repair_slot(std::string id) const {
    auto const* channels = &state->ports.channels;
    return channels->admit && channels->change && channels->unavailable.contains(id) && !state->entries.contains(id);
  }
  void checked_channel(std::uint64_t generation, ToolBindingOutcome outcome) const {
    auto* tx = &*state->current;
    auto reject = [this](std::string reason) {
      auto done = std::exchange(state->current, std::nullopt).value();
      done.finish({false, false, false, false, 0, transfer::move(reason)});
    };
    auto* candidate = std::get_if<ChannelAdmission>(&outcome);
    if(auto* reason = std::get_if<std::string>(&outcome)) return reject(std::exchange(*reason, {}));
    if(!candidate || generation != state->host->generation() || !channel_repair_slot(tx->id) || candidate->kinds.empty() ||
       candidate->kinds.front().provider != tx->id)
      return reject("Channel admission changed. Inspect the installed provider.");
    auto version = candidate->kinds.front().version;
    bool composite = candidate->composite;
    if(auto failure = state->ports.channels.admit(std::get<ChannelAdmission>(transfer::move(outcome)))) return reject(*transfer::move(failure));
    auto* entry = &state->entries.try_emplace(tx->id).first->second;
    entry->attached = false;
    entry->source = pm::Source::third_party;
    entry->channel_version.assign(transfer::move(version));
    state->ports.channels.unavailable.erase(tx->id);
    if(composite) state->composites.insert(tx->id);
    channel_action(ToolPluginAction::reload);
  }
  bool manages(std::string id) const { return state->entries.contains(id); }
  void settle_channel(Finish done, ToolPluginReceipt receipt) const { state->host->settle_channel_change(transfer::move(done), transfer::move(receipt)); }
  Enqueue begin(std::string id, ToolPluginAction action, Finish done, std::string job, bool recovering) const {
    if(job != state->replacement_job || (!job.empty() && id != state->replacement_id)) return Enqueue::full;
    auto found = state->entries.find(id);
    if(!done || static_cast<unsigned>(action) > 4) return Enqueue::invalid;
    if(state->current || state->review_pending || state->control_done) return Enqueue::full;
    bool repair = found == state->entries.end() && action == ToolPluginAction::reload && job.empty() && !recovering && channel_repair_slot(id);
    if(found == state->entries.end() && !repair) return Enqueue::invalid;
    if(repair_slot(id) && action != ToolPluginAction::reload && !(action == ToolPluginAction::detach && state->groups.contains(id))) {
      ToolPluginReceipt refused{};
      refused.diagnostic.assign("Invalid plugin manifest. Repair the original installation and reload.");
      done(transfer::move(refused));
      return Enqueue::queued;
    }
    if(state->cancelling.contains(id)) return Enqueue::full;
    if(!recovering && (state->opening.contains(id) || (state->composites.contains(id) && state->prepared.contains(id)))) {
      done({false, false, false, false, 0, "Channel startup pending. Inspect the endpoint before retrying."});
      return Enqueue::queued;
    }
    if(!recovering && action == ToolPluginAction::detach && (state->preparing.contains(id) || state->prepared.contains(id))) {
      state->cancelling.insert(id);
      auto rc = state->host->submit_binding(
          ToolBindingProbe{state->host->generation(), id, BindingProbe::cancel_prepare},
          [port = continuation, id, finish = transfer::move(done)](ToolBindingOutcome result) { port->cancelled_start(id, finish, transfer::move(result)); });
      if(rc != Enqueue::queued) state->cancelling.erase(id);
      else state->prepared.erase(id);
      return rc;
    }
    if(!recovering && (state->preparing.contains(id) || state->prepared.contains(id))) {
      done({false, false, false, false, state->host->generation(), "Plugin startup pending. Inspect the attachment before retrying."});
      return Enqueue::queued;
    }
    if(!recovering) state->pending.erase(id);
    if(!recovering && action != ToolPluginAction::attach) state->watches.erase(id);
    bool channel = repair || !found->second.channel_version.empty();
    if(channel && !state->host->reserve_continuation()) return Enqueue::closed;
    auto prior = state->unconfirmed.extract(id);
    if(prior) state->current.emplace(std::exchange(prior.mapped(), Transaction{}));
    else state->current.emplace();
    auto* tx = &*state->current;
    tx->first_publication = recovering && action == ToolPluginAction::attach;
    if(channel)
      lease::access::make_rw(tx->finish)
          .assign(Finish{ff_static::bind_once(
              [owner = continuation](auto done, ToolPluginReceipt receipt) { owner->settle_channel(std::exchange(done, {}), transfer::move(receipt)); },
              transfer::move(done))});
    else lease::access::make_rw(tx->finish).assign(transfer::move(done));
    if(prior) {
      tx->changed = false;
      tx->unloaded = false;
      tx->reconciliation_only = true;
      submit_preference(std::nullopt);
      return Enqueue::queued;
    }
    tx->id.assign(transfer::move(id));
    if(repair) {
      auto generation = state->host->generation();
      auto rc = state->host->submit_binding(
          ToolBindingProbe{generation, tx->id, BindingProbe::repair_channel},
          [owner = continuation, generation](ToolBindingOutcome outcome) { owner->checked_channel(generation, transfer::move(outcome)); });
      if(rc != Enqueue::queued) checked_channel(generation, std::string("Channel inspection unavailable. Check the installed provider."));
      return Enqueue::queued;
    }
    auto* entry = &found->second;
    if(!entry->cleanup_error.empty()) failure(entry->cleanup_error);
    else if(channel && entry->enabled && action == ToolPluginAction::reload) channel_action(action);
    else if(!channel && entry->enabled && entry->attached && action == ToolPluginAction::reload && !recovering) {
      auto generation = state->host->generation();
      auto prefix = entry->source == pm::Source::third_party ? "pal.community." : "pal.plugins_builtin.";
      auto code = state->host->submit_binding(
          ToolBindingProbe{generation, prefix + tx->id + ".native_tools", BindingProbe::validate_reload},
          [port = continuation, generation](ToolBindingOutcome outcome) { port->reload_checked(generation, transfer::move(outcome)); });
      if(code != Enqueue::queued) failure("Reload validation unavailable; existing generation retained");
    } else if(action == ToolPluginAction::detach) withdraw();
    else
      manage(tx->management.begin({1,
                                   action == ToolPluginAction::attach    ? pm::Mode::attach
                                   : action == ToolPluginAction::enable  ? pm::Mode::enable
                                   : action == ToolPluginAction::disable ? pm::Mode::disable
                                                                         : pm::Mode::reload,
                                   tx->id,
                                   {entry->source, false, entry->enabled, entry->attached, entry->attached, false, !entry->enabled,
                                    channel || entry->source == pm::Source::third_party}}));
    return Enqueue::queued;
  }
  Enqueue begin(std::string id, ToolPluginAction action, Finish done) const {
    return begin(transfer::move(id), transfer::move(action), transfer::move(done), {}, false);
  }

  Enqueue begin(std::string id, ToolPluginAction action, Finish done, std::string job) const {
    return begin(transfer::move(id), transfer::move(action), transfer::move(done), transfer::move(job), false);
  }
};
}
