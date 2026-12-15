#pragma once
#include "plugin_attach.hpp"
#define SM_DEF "plugin_publication_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_publication {
using Code = plugin_attach::Code;
using Status = plugin_attach::Status;
using Number = plugin_attach::Number;
using Phase = jacquard::PluginPublicationPhase;
using S = Phase::State;
using E = Phase::Event;
enum class Action {
    done,
    load,
    create_scope,
    start_plugin,
    register_module,
    claim,
    install_channel,
    install_execution,
    mark_publish,
    provider_refs,
    prompt_fragments,
    event_sources,
    event_handlers,
    module_capabilities,
    control_handlers,
    defer_control,
    bind_generation,
    bind_handles,
    publish_module,
    observer,
    subscriptions,
    set_attached,
    commit,
    rollback,
    retain_rollback,
    retain_generation,
    release_generation,
    publish_failure
};
enum class Result { none, complete, propagate };
enum class RecordState { none, load_failed, cleanup_failed };
struct Begin {
    std::uint64_t correlation;
    std::string id, module;
    bool rollback, generation, record, manifest, conflict;
};
struct Detail {
    Result result = Result::none;
    std::uint64_t membership = 0;
    RecordState record_state = RecordState::none;
    std::vector<std::string> errors{};
};
struct Step {
    Code code = Code::ok;
    std::uint64_t ticket = 0, sequence = 0;
    Action action = Action::done;
    std::string target{};
    Status status = Status::ok;
    Detail detail{};
    std::string diagnostic{};
};
struct Bound {
    Status status;
    std::uint64_t membership;
    std::string diagnostic;
};
struct RollbackReceipt {
    std::vector<std::string> errors;
    std::uint64_t membership;
};
using Payload = std::variant<plugin_attach::CallbackReceipt, Bound, RollbackReceipt>;
struct Settle {
    std::uint64_t ticket, sequence;
    Action action;
    std::string target;
    Payload payload;
};
inline constexpr std::optional<S> target(S from, E event) noexcept {
    for (auto edge : Phase::Tab::kEdges)
        if (edge.from == from && edge.event == event)
            return edge.to;
    return {};
}
// The native effect ordinal follows its generated state ordinal. The
// Jacquard relation, not a handwritten successor switch, selects the phase.
struct NextEffect {
    E event;
    Action action;
};
inline constexpr std::optional<NextEffect> success_effect(S phase) noexcept {
    std::optional<NextEffect> next;
    for (auto edge : Phase::Tab::kEdges) {
        if (edge.from != phase || edge.event == E::Rollback || edge.event == E::Finish)
            continue;
        if (next)
            return {};
        next = NextEffect{edge.event, static_cast<Action>(edge.to)};
    }
    return next;
}
static_assert(static_cast<unsigned>(S::Load) == static_cast<unsigned>(Action::load));
static_assert(static_cast<unsigned>(S::Commit) == static_cast<unsigned>(Action::commit));
static_assert(static_cast<unsigned>(S::PublishFailure) ==
              static_cast<unsigned>(Action::publish_failure));
class Owner final {
    struct Attempt {
        std::uint64_t correlation;
        std::string id;
        S phase = S::Start;
        Step pending{};
        std::uint64_t membership = 0;
        RecordState record = RecordState::load_failed;
        std::string primary{};
        std::vector<std::string> cleanup{};
    };
    std::map<std::uint64_t, Attempt> attempts_;
    std::uint64_t next_ = 1;
    static Step advance(Attempt& a, E event, Action action, Status status = Status::ok,
                        Result result = Result::none, RecordState record = RecordState::none,
                        std::vector<std::string> errors = {}, std::string diagnostic = {}) {
        auto phase = target(a.phase, event);
        if (!phase || (action == Action::done
                           ? *phase != S::Done
                           : static_cast<unsigned>(*phase) != static_cast<unsigned>(action)))
            return {Code::invalid};
        if (a.pending.sequence == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        a.phase = *phase;
        a.pending = {Code::ok,
                     a.pending.ticket,
                     a.pending.sequence + 1,
                     action,
                     action == Action::done ? std::string{} : a.id,
                     status,
                     {result, a.membership, record, std::move(errors)},
                     std::move(diagnostic)};
        return a.pending;
    }
    static Step finish(Attempt& a, Status status, Result result = Result::complete,
                       std::string diagnostic = {}) {
        return advance(a, E::Finish, Action::done, status, result, RecordState::none, {},
                       std::move(diagnostic));
    }
    static Step publish_failure(Attempt& a) {
        auto diagnostic = a.primary;
        if (!a.cleanup.empty())
            diagnostic += "\n" + plugin_attach::join(a.cleanup, "\n");
        return advance(a, E::PublishFailure, Action::publish_failure, Status::ok, Result::none,
                       a.record, {}, std::move(diagnostic));
    }
    static Step fail(Attempt& a, std::string diagnostic) {
        a.primary = std::move(diagnostic);
        return advance(a, E::Rollback, Action::rollback);
    }

  public:
    [[nodiscard]] Step begin(Begin value) {
        if (!value.correlation || (value.id.empty() && (value.record || value.manifest)) ||
            std::ranges::any_of(attempts_, [&](auto const& row) {
                return row.second.correlation == value.correlation || row.second.id == value.id;
            }))
            return {Code::invalid};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        Attempt a{value.correlation, std::move(value.id)};
        a.pending.ticket = ticket;
        auto found = attempts_.emplace(ticket, std::move(a)).first;
        auto& current = found->second;
        if (value.rollback)
            return finish(current, Status::error);
        if (value.generation)
            return finish(current, Status::ok);
        if (!value.record || !value.manifest)
            return finish(current, Status::not_found);
        if (value.conflict) {
            current.primary = "module already registered: " + value.module;
            return publish_failure(current);
        }
        return advance(current, E::Load, Action::load);
    }
    [[nodiscard]] Step settle(Settle value) {
        auto found = attempts_.find(value.ticket);
        if (found == attempts_.end())
            return {Code::stale};
        auto& a = found->second;
        if (a.pending.sequence != value.sequence || a.pending.action != value.action ||
            a.pending.target != value.target || a.phase == S::Done)
            return {Code::stale};
        if (a.pending.sequence == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        if (value.action == Action::bind_generation) {
            auto* bound = std::get_if<Bound>(&value.payload);
            if (!bound)
                return {Code::invalid};
            if (bound->status != Status::ok) {
                if (bound->membership)
                    return {Code::invalid}; // unresolved claim must remain pinned
                return fail(a, std::move(bound->diagnostic));
            }
            if (!bound->membership)
                return {Code::invalid};
            a.membership = bound->membership;
            return advance(a, E::BindHandles, Action::bind_handles);
        }
        if (value.action == Action::rollback) {
            if (auto* receipt = std::get_if<RollbackReceipt>(&value.payload)) {
                if (receipt->membership && receipt->membership != a.membership)
                    return {Code::invalid};
                a.cleanup = std::move(receipt->errors);
                if (!a.cleanup.empty()) {
                    if (!a.membership) {
                        a.record = RecordState::cleanup_failed;
                        return advance(a, E::RetainRollback, Action::retain_rollback);
                    }
                    if (receipt->membership) {
                        a.record = RecordState::cleanup_failed;
                        return advance(a, E::RetainGeneration, Action::retain_generation,
                                       Status::ok, Result::none, RecordState::none, a.cleanup);
                    }
                } else if (receipt->membership)
                    return advance(a, E::ReleaseGeneration, Action::release_generation);
                return publish_failure(a);
            }
        }
        auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload);
        if (!receipt)
            return {Code::invalid};
        if (static_cast<unsigned>(value.action) >= static_cast<unsigned>(Action::rollback)) {
            if (receipt->status != Status::ok)
                return finish(a, Status::error, Result::propagate, std::move(receipt->detail));
            if (value.action == Action::publish_failure)
                return finish(a, Status::error);
            if (value.action == Action::rollback)
                return {Code::invalid};
            return publish_failure(a);
        }
        if (receipt->status != Status::ok)
            return fail(a, std::move(receipt->detail));
        if (value.action == Action::commit)
            return finish(a, Status::ok);
        auto next = success_effect(a.phase);
        if (!next)
            return {Code::invalid};
        return advance(a, next->event, next->action);
    }
    [[nodiscard]] Step observe(std::uint64_t ticket) const {
        auto found = attempts_.find(ticket);
        return found == attempts_.end() ? Step{Code::stale} : found->second.pending;
    }
    [[nodiscard]] Step lookup(std::uint64_t correlation) const {
        auto found = std::ranges::find_if(
            attempts_, [&](auto const& row) { return row.second.correlation == correlation; });
        return found == attempts_.end() ? Step{Code::stale} : found->second.pending;
    }
    [[nodiscard]] Code close(std::uint64_t ticket) {
        auto found = attempts_.find(ticket);
        if (found == attempts_.end())
            return Code::stale;
        if (found->second.phase != S::Done)
            return Code::unavailable;
        attempts_.erase(found);
        return Code::ok;
    }
    [[nodiscard]] std::size_t active() const noexcept {
        return attempts_.size();
    }
};
}
