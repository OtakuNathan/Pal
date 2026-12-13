#pragma once
#include "plugin_attach.hpp"
#define SM_DEF "plugin_management_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_management {
using Code = plugin_attach::Code;
using Status = plugin_attach::Status;
using Number = plugin_attach::Number;
using Phase = jacquard::PluginManagementPhase;
using S = Phase::State;
using E = Phase::Event;
enum class Mode { attach, reload, enable, disable };
enum class Source { missing, first_party, third_party };
enum class Action {
    done,
    detach,
    probe_generation,
    stage_enable,
    attach,
    restore_enable,
    commit_enable,
    disable_write
};
enum class Result {
    none,
    removal_pending,
    missing,
    disabled,
    cleanup_pending,
    preserved,
    operation,
    detach_refused,
    enabled,
    disabled_written,
    restore_failed,
    write_rejected,
    write_unconfirmed
};
struct Facts {
    Source source;
    bool removal, enabled, attached, generation, rollback, previously_disabled;
    bool commit_after_attach = false;
};
struct Begin {
    std::uint64_t correlation;
    Mode mode;
    std::string id;
    Facts facts;
};
struct Detail {
    Source source = Source::missing;
    bool previous_enabled = false, previously_disabled = false;
    Result result = Result::none;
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
struct Fact {
    bool value;
};
struct WriteRejected {
    std::string diagnostic;
};
struct WriteObserved {
    bool enabled;
};
using Payload = std::variant<Fact, plugin_attach::CallbackReceipt, WriteRejected, WriteObserved>;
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
class Owner final {
    struct Attempt {
        std::uint64_t correlation;
        Mode mode;
        std::string id;
        Facts facts;
        S phase = S::Start;
        Step pending{};
        bool probe_after_cleanup = false, simple_enable = false;
        Status attach_status = Status::ok;
    };
    std::map<std::uint64_t, Attempt> attempts_;
    std::uint64_t next_ = 1;
    static Step advance(Attempt& a, E event, Action action, Status status = Status::ok,
                        Result result = Result::none, std::string diagnostic = {}) {
        auto phase = target(a.phase, event);
        if (!phase)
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
                     {a.facts.source, a.facts.enabled, a.facts.previously_disabled, result},
                     std::move(diagnostic)};
        return a.pending;
    }
    static Step finish(Attempt& a, Status status, Result result, std::string diagnostic = {}) {
        return advance(a, E::Finish, Action::done, status, result, std::move(diagnostic));
    }
    static Step decide(Attempt& a) {
        auto facts = a.facts;
        if (a.mode != Mode::disable && facts.removal)
            return finish(a, Status::error, Result::removal_pending);
        if (facts.source == Source::missing)
            return finish(a, Status::not_found, Result::missing);
        if (a.mode == Mode::enable) {
            a.simple_enable = (facts.source == Source::first_party || facts.commit_after_attach) &&
                              facts.attached;
            return advance(a, E::Stage, Action::stage_enable);
        }
        if (a.mode == Mode::disable) {
            if (facts.generation || facts.rollback)
                return advance(a, E::Detach, Action::detach);
            return advance(a, E::Disable, Action::disable_write);
        }
        if (!facts.enabled)
            return finish(a, Status::forbidden, Result::disabled);
        if (a.mode == Mode::attach) {
            if (facts.rollback)
                return finish(a, Status::error, Result::cleanup_pending);
            if (facts.generation)
                return finish(a, facts.attached ? Status::ok : Status::error, Result::preserved);
        } else if (facts.rollback || facts.generation) {
            a.probe_after_cleanup = facts.rollback;
            return advance(a, E::Detach, Action::detach);
        }
        return advance(a, E::Attach, Action::attach);
    }

  public:
    [[nodiscard]] Step begin(Begin value) {
        if (!value.correlation || static_cast<unsigned>(value.mode) > 3 ||
            static_cast<unsigned>(value.facts.source) > 2 ||
            (value.id.empty() && value.facts.source != Source::missing) ||
            std::ranges::any_of(attempts_, [&](auto const& row) {
                return row.second.correlation == value.correlation;
            }))
            return {Code::invalid};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        Attempt a{value.correlation, value.mode, std::move(value.id), value.facts};
        a.pending.ticket = ticket;
        auto found = attempts_.emplace(ticket, std::move(a)).first;
        return decide(found->second);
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
        if (value.action == Action::commit_enable || value.action == Action::disable_write) {
            if (auto* observation = std::get_if<WriteObserved>(&value.payload))
                return finish(a, Status::error, Result::write_unconfirmed,
                              observation->enabled ? "Current preference is enabled."
                                                   : "Current preference is disabled.");
            if (auto* rejection = std::get_if<WriteRejected>(&value.payload))
                return finish(a, Status::error, Result::write_rejected,
                              std::move(rejection->diagnostic));
        }
        switch (value.action) {
        case Action::detach:
            if (auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload)) {
                if (receipt->status != Status::ok)
                    return finish(a, receipt->status, Result::detach_refused);
                if (a.mode == Mode::disable)
                    return advance(a, E::Disable, Action::disable_write);
                if (a.probe_after_cleanup) {
                    a.probe_after_cleanup = false;
                    return advance(a, E::Probe, Action::probe_generation);
                }
                return advance(a, E::Attach, Action::attach);
            }
            break;
        case Action::probe_generation:
            if (auto* fact = std::get_if<Fact>(&value.payload))
                return fact->value ? advance(a, E::Detach, Action::detach)
                                   : advance(a, E::Attach, Action::attach);
            break;
        case Action::stage_enable:
            if (auto* fact = std::get_if<Fact>(&value.payload)) {
                if (!fact->value)
                    return finish(a, Status::not_found, Result::missing);
                if (a.simple_enable)
                    return advance(a, E::Commit, Action::commit_enable);
                return advance(a, E::Attach, Action::attach);
            }
            break;
        case Action::attach:
            if (auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload)) {
                if (a.mode != Mode::enable)
                    return finish(a, receipt->status, Result::operation);
                a.attach_status = receipt->status;
                if (a.attach_status != Status::ok)
                    return advance(a, E::Restore, Action::restore_enable);
                if (a.facts.source == Source::first_party || a.facts.commit_after_attach)
                    return advance(a, E::Commit, Action::commit_enable);
                return finish(a, Status::ok, Result::operation);
            }
            break;
        case Action::restore_enable:
            if (auto* fact = std::get_if<Fact>(&value.payload))
                return fact->value ? finish(a, a.attach_status, Result::operation)
                                   : finish(a, Status::error, Result::restore_failed,
                                            "plugin enable preference restoration refused");
            break;
        case Action::commit_enable:
            if (auto* fact = std::get_if<Fact>(&value.payload); fact && fact->value)
                return finish(a, Status::ok, a.simple_enable ? Result::enabled : Result::operation);
            break;
        case Action::disable_write:
            if (auto* fact = std::get_if<Fact>(&value.payload))
                return fact->value ? finish(a, Status::ok, Result::disabled_written)
                                   : finish(a, Status::not_found, Result::missing);
            break;
        case Action::done:
            break;
        }
        return {Code::invalid};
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
        auto phase = found->second.phase;
        // A missing write receipt is not an abort proof. Keep its exact
        // attempt, so the language boundary refuses new admission.
        if (phase == S::StageEnable || phase == S::RestoreEnable || phase == S::CommitEnable ||
            phase == S::DisableWrite || (phase == S::Attach && found->second.mode == Mode::enable))
            return Code::unavailable;
        if (phase != S::Done && target(phase, E::Abort) != S::Done)
            return Code::invalid;
        attempts_.erase(found);
        return Code::ok;
    }
    [[nodiscard]] std::size_t active() const noexcept {
        return attempts_.size();
    }
};
}
