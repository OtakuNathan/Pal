#pragma once
#include "../include/pal_native/read_range.hpp"
#include "../include/pal_native/transfer.hpp"
#include <lease/lease.hpp>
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
        Step advance(E event, Action action, Status status, Result result, std::string diagnostic) {
            auto updated_phase = target(phase, event);
            if (!updated_phase)
                return {Code::invalid};
            if (pending.sequence == std::numeric_limits<std::uint64_t>::max())
                return {Code::exhausted};
            Step updated{Code::ok,
                         pending.ticket,
                         pending.sequence + 1,
                         action,
                         action == Action::done ? std::string{} : id,
                         status,
                         {facts.source, facts.enabled, facts.previously_disabled, result},
                         transfer::move(diagnostic)};
            phase = *updated_phase;
            lease::access::make_rw(pending).assign(transfer::move(updated));
            return pending;
        }
        Step advance(E event, Action action) {
            return advance(transfer::move(event), transfer::move(action), Status::ok, Result::none,
                           {});
        }

        Step finish(Status status, Result result, std::string diagnostic) {
            return advance(E::Finish, Action::done, status, result, transfer::move(diagnostic));
        }
        Step finish(Status status, Result result) {
            return finish(transfer::move(status), transfer::move(result), {});
        }

        Step decide() {

            if (mode != Mode::disable && facts.removal)
                return finish(Status::error, Result::removal_pending);
            if (facts.source == Source::missing)
                return finish(Status::not_found, Result::missing);
            if (mode == Mode::enable) {
                simple_enable =
                    (facts.source == Source::first_party || facts.commit_after_attach) &&
                    facts.attached;
                return advance(E::Stage, Action::stage_enable);
            }
            if (mode == Mode::disable) {
                if (facts.generation || facts.rollback)
                    return advance(E::Detach, Action::detach);
                return advance(E::Disable, Action::disable_write);
            }
            if (!facts.enabled)
                return finish(Status::forbidden, Result::disabled);
            if (mode == Mode::attach) {
                if (facts.rollback)
                    return finish(Status::error, Result::cleanup_pending);
                if (facts.generation)
                    return finish(facts.attached ? Status::ok : Status::error, Result::preserved);
            } else if (facts.rollback || facts.generation) {
                probe_after_cleanup = facts.rollback;
                return advance(E::Detach, Action::detach);
            }
            return advance(E::Attach, Action::attach);
        }
        Step settle(Settle value) {
            if (pending.sequence != value.sequence || pending.action != value.action ||
                pending.target != value.target || phase == S::Done)
                return {Code::stale};
            if (pending.sequence == std::numeric_limits<std::uint64_t>::max())
                return {Code::exhausted};
            if (value.action == Action::commit_enable || value.action == Action::disable_write) {
                if (auto* observation = std::get_if<WriteObserved>(&value.payload))
                    return finish(Status::error, Result::write_unconfirmed,
                                  observation->enabled ? "Current preference is enabled."
                                                       : "Current preference is disabled.");
                if (std::holds_alternative<WriteRejected>(value.payload))
                    return finish(
                        Status::error, Result::write_rejected,
                        std::get<WriteRejected>(transfer::move(value).payload).diagnostic);
            }
            switch (value.action) {
            case Action::detach:
                if (auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload)) {
                    if (receipt->status != Status::ok)
                        return finish(receipt->status, Result::detach_refused);
                    if (mode == Mode::disable)
                        return advance(E::Disable, Action::disable_write);
                    if (probe_after_cleanup) {
                        probe_after_cleanup = false;
                        return advance(E::Probe, Action::probe_generation);
                    }
                    return advance(E::Attach, Action::attach);
                }
                break;
            case Action::probe_generation:
                if (auto* fact = std::get_if<Fact>(&value.payload))
                    return fact->value ? advance(E::Detach, Action::detach)
                                       : advance(E::Attach, Action::attach);
                break;
            case Action::stage_enable:
                if (auto* fact = std::get_if<Fact>(&value.payload)) {
                    if (!fact->value)
                        return finish(Status::not_found, Result::missing);
                    if (simple_enable)
                        return advance(E::Commit, Action::commit_enable);
                    return advance(E::Attach, Action::attach);
                }
                break;
            case Action::attach:
                if (auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload)) {
                    if (mode != Mode::enable)
                        return finish(receipt->status, Result::operation);
                    attach_status = receipt->status;
                    if (attach_status != Status::ok)
                        return advance(E::Restore, Action::restore_enable);
                    if (facts.source == Source::first_party || facts.commit_after_attach)
                        return advance(E::Commit, Action::commit_enable);
                    return finish(Status::ok, Result::operation);
                }
                break;
            case Action::restore_enable:
                if (auto* fact = std::get_if<Fact>(&value.payload))
                    return fact->value ? finish(attach_status, Result::operation)
                                       : finish(Status::error, Result::restore_failed,
                                                "plugin enable preference restoration refused");
                break;
            case Action::commit_enable:
                if (auto* fact = std::get_if<Fact>(&value.payload); fact && fact->value)
                    return finish(Status::ok, simple_enable ? Result::enabled : Result::operation);
                break;
            case Action::disable_write:
                if (auto* fact = std::get_if<Fact>(&value.payload))
                    return fact->value ? finish(Status::ok, Result::disabled_written)
                                       : finish(Status::not_found, Result::missing);
                break;
            case Action::done:
                break;
            }
            return {Code::invalid};
        }
    };
    std::map<std::uint64_t, Attempt> attempts_;
    std::uint64_t next_ = 1;

  public:
    [[nodiscard]] Step begin(Begin value) {
        if (!value.correlation || static_cast<unsigned>(value.mode) > 3 ||
            static_cast<unsigned>(value.facts.source) > 2 ||
            (value.id.empty() && value.facts.source != Source::missing) ||
            read_range::any(attempts_.begin(), attempts_.end(),
                            [correlation = value.correlation](auto const* row) {
                                return row->second.correlation == correlation;
                            }))
            return {Code::invalid};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        auto facts = value.facts;
        Attempt a{value.correlation, value.mode, transfer::move(value).id, facts};
        a.pending.ticket = ticket;
        auto found = attempts_.emplace(ticket, transfer::move(a)).first;
        return found->second.decide();
    }
    [[nodiscard]] Step settle(Settle value) {
        auto found = attempts_.find(value.ticket);
        if (found == attempts_.end())
            return {Code::stale};
        return found->second.settle(transfer::move(value));
    }
    [[nodiscard]] Step observe(std::uint64_t ticket) const {
        auto found = attempts_.find(ticket);
        return found == attempts_.end() ? Step{Code::stale} : found->second.pending;
    }
    [[nodiscard]] Step lookup(std::uint64_t correlation) const {
        auto found =
            read_range::first(attempts_.begin(), attempts_.end(), [correlation](auto const* row) {
                return row->second.correlation == correlation;
            });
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
