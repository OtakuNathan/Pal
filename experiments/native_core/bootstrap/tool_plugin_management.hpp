#pragma once
#include "native_tool_execution.hpp"
#include "../config/plugin_management.hpp"
#include "../config/plugin_data.hpp"
#include "../config/plugin_preferences.hpp"
#include "../config/plugin_retirement.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::bootstrap {
namespace pd = config::plugin_data;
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
  };
  struct Transaction {
    std::string id;
    Finish finish;
    bool changed = false, unloaded = false, enabling = false;
    bool write_unknown = false, reconciliation_only = false;
    std::string error{};
    pm::Owner management;
    pr::Owner retirement;
    pa::Owner attachment;
    std::optional<pm::Step> parent{};
    std::optional<pr::Step> retiring{};
    std::optional<pa::Step> mounting{};
    std::optional<ToolFacetManifest> staged{};
    std::optional<std::unique_ptr<TaskEventSource>> events{};
    std::uint64_t candidate{};
  };
  struct State {
    lease::access::exclusive_access<NativeToolExecutionHost> host;
    std::map<std::string, Registration> entries;
    std::uint64_t issued;
    std::optional<Transaction> current;
    TaskEventPort task_events{};
    std::string database{};
    std::map<std::string, Transaction> unconfirmed{};
  };
  std::unique_ptr<State> state;
  lease::access::shared_access<Management const> continuation = lease::access::make_ro(std::as_const(*this));
  explicit Management(lease::access::exclusive_access<NativeToolExecutionHost> host, std::uint64_t generation)
      : state(new(std::nothrow) State{std::move(host), {}, generation, {}}) {}

  void finish(bool ok) const {
    auto tx = std::move(*state->current);
    state->current.reset();
    auto const& entry = state->entries.find(tx.id)->second;
    tx.finish(
        {ok, tx.changed, tx.unloaded, entry.attached, state->host->generation(), std::move(tx.error), entry.enabled, tx.write_unknown, tx.reconciliation_only});
  }
  void failure(std::string error) const {
    state->current->error = std::move(error);
    finish(false);
  }
  void child_done(Status status) const {
    auto& tx = *state->current;
    if(!tx.parent) return finish(status == Status::ok);
    auto step = std::move(*tx.parent);
    manage(tx.management.settle({step.ticket, step.sequence, step.action, std::move(step.target), pa::CallbackReceipt{status, tx.error}}));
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
    PreferenceReply apply() const;
  };
  void preference_result(PreferenceReply reply) const {
    auto& tx = *state->current;
    auto& entry = state->entries.find(tx.id)->second;
    auto status = reply.status;
    if(tx.reconciliation_only || status.extent == pd::Extent::unknown || (status.ok() && status.extent != pd::Extent::committed)) {
      if(!tx.reconciliation_only)
        tx.error = "Plugin preference commit unconfirmed (SQLite " + std::to_string(status.system) + ", cleanup " + std::to_string(status.cleanup) + ").";
      if(!reply.observed) {
        auto done = std::move(tx.finish);
        auto diagnostic = tx.error + " Preference read failed (SQLite " + std::to_string(reply.read_error) + "). The next request will only recheck storage.";
        ToolPluginReceipt receipt{false,         tx.changed, tx.unloaded,           entry.attached, state->host->generation(), std::move(diagnostic),
                                  entry.enabled, true,       tx.reconciliation_only};
        auto id = tx.id;
        state->unconfirmed.emplace(std::move(id), std::move(tx));
        state->current.reset();
        return done(std::move(receipt));
      }
      auto step = std::move(*tx.parent);
      auto settled = tx.management.settle({step.ticket, step.sequence, step.action, std::move(step.target), pm::WriteObserved{*reply.observed}});
      if(settled.code != Code::ok || settled.detail.result != pm::Result::write_unconfirmed) return failure("Plugin preference observation rejected");
      entry.enabled = *reply.observed;
      tx.write_unknown = !tx.reconciliation_only;
      tx.error += " " + settled.diagnostic;
      if(tx.reconciliation_only) tx.error += " Requested action not submitted.";
      return manage(std::move(settled));
    }
    auto step = std::move(*tx.parent);
    if(!status.ok()) {
      tx.error = "Plugin preference write failed (SQLite " + std::to_string(status.system) + ", cleanup " + std::to_string(status.cleanup) + ").";
      return manage(tx.management.settle({step.ticket, step.sequence, step.action, std::move(step.target), pm::WriteRejected{tx.error}}));
    }
    entry.enabled = step.action == pm::Action::commit_enable;
    tx.changed = true;
    manage(tx.management.settle({step.ticket, step.sequence, step.action, std::move(step.target), pm::Fact{true}}));
  }
  void submit_preference(std::optional<bool> desired) const {
    auto& tx = *state->current;
    auto code =
        state->host->submit_lane<Preference, PreferenceReply>({state->database, tx.id, desired, state->entries.find(tx.id)->second.default_enabled},
                                                              [port = continuation](PreferenceReply reply) { port->preference_result(std::move(reply)); });
    if(code != Enqueue::queued) preference_result({{pd::Code::unavailable}, {}, SQLITE_ABORT});
  }
  void manage(pm::Step step) const {
    auto& tx = *state->current;
    if(step.code != Code::ok) return failure("plugin management receipt rejected");
    tx.parent = step;
    switch(step.action) {
    case pm::Action::done:
      if(tx.management.close(step.ticket) != Code::ok) return failure("plugin management close rejected");
      if(step.detail.result == pm::Result::disabled) tx.error = "Plugin is disabled. Enable it before attaching.";
      return finish(step.status == Status::ok);
    case pm::Action::stage_enable:
    case pm::Action::restore_enable:
      tx.enabling = step.action == pm::Action::stage_enable;
      return manage(tx.management.settle({step.ticket, step.sequence, step.action, std::move(step.target), pm::Fact{true}}));
    case pm::Action::commit_enable:
    case pm::Action::disable_write:
      return submit_preference(step.action == pm::Action::commit_enable);
    case pm::Action::detach:
      return withdraw();
    case pm::Action::attach:
      return mount(tx.attachment.begin({1, tx.id, false, false, true, {}}));
    default:
      return failure("unexpected plugin preference operation");
    }
  }
  void mount(pa::Step step) const {
    auto& tx = *state->current;
    if(step.code != Code::ok) return failure("plugin attachment receipt rejected");
    tx.mounting = step;
    switch(step.action) {
    case pa::Action::blockers:
    case pa::Action::list_restore:
      return mount(tx.attachment.settle({step.ticket, step.sequence, step.action, std::move(step.target), pa::Names{}}));
    case pa::Action::attach_self:
      return stage(true);
    case pa::Action::done:
      if(tx.attachment.close(step.ticket) != Code::ok) return failure("plugin attachment close rejected");
      return child_done(step.status);
    default:
      return failure("unexpected plugin dependency");
    }
  }
  void withdraw() const {
    auto& tx = *state->current;
    bool active = state->entries.find(tx.id)->second.attached;
    retire(tx.retirement.begin({1, tx.id, active ? pr::Member::generation : pr::Member::vacant, active ? state->host->generation() : 0, true, false}));
  }
  void retired(pr::Payload payload) const {
    auto& tx = *state->current;
    auto step = std::move(*tx.retiring);
    retire(tx.retirement.settle({step.ticket, step.sequence, step.action, std::move(step.target), std::move(payload)}));
  }
  void retire(pr::Step step) const {
    if(step.code != Code::ok) return failure("plugin retirement receipt rejected");
    auto& tx = *state->current;
    auto& entry = state->entries.find(tx.id)->second;
    tx.retiring = step;
    switch(step.action) {
    case pr::Action::preflight:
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
      entry.attached = false;
      break;
    case pr::Action::cleanup:
      return release(step.detail.membership, false, false);
    case pr::Action::retain_failure:
      entry.cleanup_error = tx.error;
      break;
    case pr::Action::done:
      if(tx.retirement.close(step.ticket) != Code::ok) return failure("plugin retirement close rejected");
      return child_done(step.status);
    }
    retired(pa::CallbackReceipt{Status::ok, {}});
  }
  void staged(bool attach, Status status) const {
    auto& tx = *state->current;
    pa::CallbackReceipt receipt{status, tx.error};
    if(!attach) return retired(std::move(receipt));
    auto step = std::move(*tx.mounting);
    mount(tx.attachment.settle({step.ticket, step.sequence, step.action, std::move(step.target), std::move(receipt)}));
  }
  void stage(bool attach) const {
    auto& tx = *state->current;
    auto base = state->host->generation();
    state->issued = std::max(state->issued, base);
    if(state->issued == std::numeric_limits<std::uint64_t>::max()) {
      tx.error = "plugin generation exhausted";
      return staged(attach, Status::error);
    }
    tx.candidate = ++state->issued;
    auto code =
        state->host->submit_binding(ToolBindingChange{base, tx.candidate, "pal.plugins_builtin." + tx.id + ".native_tools", attach, attach && tx.enabling},
                                    [port = continuation, attach, base](ToolBindingOutcome result) { port->on_stage(attach, base, std::move(result)); });
    if(code != Enqueue::queued) on_stage(attach, base, std::string("plugin staging not submitted"));
  }
  void on_stage(bool attach, std::uint64_t base, ToolBindingOutcome result) const {
    auto& tx = *state->current;
    if(auto* error = std::get_if<std::string>(&result)) {
      tx.error = std::move(*error);
      return staged(attach, Status::error);
    }
    auto* candidate = std::get_if<ToolFacetManifest>(&result);
    auto* binding = std::get_if<TaskBinding>(&result);
    if(binding && state->task_events.plugin == tx.id && state->task_events.sink && bool(binding->source) == attach) {
      candidate = &binding->manifest;
      tx.events.emplace(std::move(binding->source));
    }
    if(!candidate || (state->task_events.plugin == tx.id && !tx.events) || candidate->generation != tx.candidate || state->host->generation() != base) {
      tx.error = "plugin staging generation mismatch";
      return release(tx.candidate, attach, true);
    }
    tx.staged.emplace(std::move(*candidate));
    if(attach) return publish(true);
    staged(false, Status::ok);
  }
  void publish(bool attach) const {
    auto& tx = *state->current;
    auto error = state->host->publish_routes(
        state->host->generation(), std::move(*tx.staged), [port = continuation, attach](std::uint64_t old) { port->published(attach, old); },
        std::move(tx.events));
    if(error) {
      tx.error = std::move(error->diagnostic);
      return release(tx.candidate, attach, true);
    }
  }
  void published(bool attach, std::uint64_t old) const {
    auto& tx = *state->current;
    tx.changed = true;
    if(!attach) {
      tx.unloaded = true;
      return staged(false, Status::ok);
    }
    state->entries.find(tx.id)->second.attached = true;
    release(old, true, false);
  }
  void release(std::uint64_t id, bool attach, bool rollback) const {
    auto code = state->host->submit_binding(ToolBindingRelease{id}, [port = continuation, id, attach, rollback](ToolBindingOutcome result) {
      port->released(id, attach, rollback, std::move(result));
    });
    if(code != Enqueue::queued) released(id, attach, rollback, std::string("plugin cleanup not submitted"));
  }
  void released(std::uint64_t id, bool attach, bool rollback, ToolBindingOutcome result) const {
    auto& tx = *state->current;
    auto* receipt = std::get_if<ToolBindingReleased>(&result);
    bool ok = receipt && receipt->generation == id;
    if(!ok) {
      if(!tx.error.empty()) tx.error += "; ";
      auto* error = std::get_if<std::string>(&result);
      tx.error += error ? *error : "plugin cleanup receipt mismatch";
      state->entries.find(tx.id)->second.cleanup_error = tx.error;
    }
    if(attach || rollback) return staged(attach, ok && !rollback ? Status::ok : Status::error);
    pr::Errors errors;
    if(!ok) errors.values.push_back(tx.error);
    retired(std::move(errors));
  }
  Enqueue begin(std::string id, ToolPluginAction action, Finish done) const {
    auto found = state->entries.find(id);
    if(found == state->entries.end() || !done || static_cast<unsigned>(action) > 4) return Enqueue::invalid;
    if(state->current) return Enqueue::full;
    auto& entry = found->second;
    state->current.emplace();
    auto& tx = *state->current;
    tx.id = std::move(id);
    tx.finish = std::move(done);
    if(auto prior = state->unconfirmed.extract(tx.id); prior) {
      auto next = std::move(tx.finish);
      tx = std::move(prior.mapped());
      tx.finish = std::move(next);
      tx.changed = tx.unloaded = false;
      tx.reconciliation_only = true;
      submit_preference(std::nullopt);
    } else if(!entry.cleanup_error.empty()) failure(entry.cleanup_error);
    else if(action == ToolPluginAction::detach) withdraw();
    else
      manage(tx.management.begin({1,
                                  action == ToolPluginAction::attach    ? pm::Mode::attach
                                  : action == ToolPluginAction::enable  ? pm::Mode::enable
                                  : action == ToolPluginAction::disable ? pm::Mode::disable
                                                                        : pm::Mode::reload,
                                  tx.id,
                                  {pm::Source::first_party, false, entry.enabled, entry.attached, entry.attached, false, !entry.enabled}}));
    return Enqueue::queued;
  }
};
}
