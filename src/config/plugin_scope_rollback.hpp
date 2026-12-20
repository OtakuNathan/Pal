#pragma once
#include "plugin_attach.hpp"
#include "plugin_registration.hpp"
#define SM_DEF "plugin_scope_rollback_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_scope_rollback {
using Code = plugin_attach::Code;
using Status = plugin_attach::Status;
using Number = plugin_attach::Number;
using Phase = jacquard::PluginScopeRollbackPhase;
using S = Phase::State;
using E = Phase::Event;
using Registration = plugin_registration::State;
enum class Action {
    done,
    prepare,
    begin_retirement,
    revoke,
    unmount,
    withdraw_surface,
    unregister,
    mark_withdrawn,
    close_stack,
    drop_import,
    inspect_registration,
    close_registration
};
enum class Result { none, complete, propagate };
struct Begin {
    std::uint64_t correlation;
    std::string id;
    bool scope, candidate;
};
struct Detail {
    Result result = Result::none;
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
struct PhaseReceipt {
    Status status;
    Registration phase;
    std::string diagnostic;
};
struct Errors {
    std::vector<std::string> values;
};
using Payload = std::variant<plugin_attach::CallbackReceipt, PhaseReceipt, Errors>;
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
        std::string id;
        bool scope, candidate;
        S phase = S::Start;
        Step pending{};
    };
    std::map<std::uint64_t, Attempt> attempts_;
    std::uint64_t next_ = 1;
    static Step advance(Attempt& a, E event, Action action, Status status = Status::ok,
                        Result result = Result::none, std::vector<std::string> errors = {},
                        std::string diagnostic = {}) {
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
                     {result, std::move(errors)},
                     std::move(diagnostic)};
        return a.pending;
    }
    static Step finish(Attempt& a, std::vector<std::string> errors = {}) {
        auto status = errors.empty() ? Status::ok : Status::error;
        return advance(a, E::Finish, Action::done, status, Result::complete, std::move(errors));
    }
    static Step propagate(Attempt& a, std::string diagnostic) {
        return advance(a, E::Finish, Action::done, Status::error, Result::propagate, {},
                       std::move(diagnostic));
    }

  public:
    [[nodiscard]] Step begin(Begin value) {
        if (!value.correlation || value.id.empty() || (value.candidate && !value.scope) ||
            std::ranges::any_of(attempts_, [&](auto const& row) {
                return row.second.correlation == value.correlation || row.second.id == value.id;
            }))
            return {Code::invalid};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        Attempt a{value.correlation, std::move(value.id), value.scope, value.candidate};
        a.pending.ticket = ticket;
        auto found = attempts_.emplace(ticket, std::move(a)).first;
        auto& current = found->second;
        if (!value.scope)
            return advance(current, E::DropImport, Action::drop_import);
        if (value.candidate)
            return advance(current, E::Prepare, Action::prepare);
        return advance(current, E::BeginRetirement, Action::begin_retirement);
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
        if (value.action == Action::begin_retirement ||
            value.action == Action::inspect_registration) {
            auto* receipt = std::get_if<PhaseReceipt>(&value.payload);
            if (!receipt)
                return {Code::invalid};
            if (receipt->status != Status::ok) {
                if (value.action == Action::begin_retirement)
                    return finish(a, {"Registration retirement failed:\n" + receipt->diagnostic});
                return propagate(a, std::move(receipt->diagnostic));
            }
            if (value.action == Action::inspect_registration) {
                if (receipt->phase == Registration::Cleaning)
                    return advance(a, E::CloseRegistration, Action::close_registration);
                return receipt->phase == Registration::Closed
                           ? finish(a)
                           : propagate(a,
                                       "scope cleanup returned an unexpected registration phase");
            }
            if (receipt->phase == Registration::Withdrawing) {
                if (!a.candidate)
                    return propagate(a, "scope withdrawal has no exact module handle");
                return advance(a, E::Revoke, Action::revoke);
            }
            if (receipt->phase != Registration::Cleaning && receipt->phase != Registration::Closed)
                return propagate(a, "scope retirement returned an unexpected registration phase");
            return advance(a, E::CloseStack, Action::close_stack);
        }
        if (value.action == Action::close_stack) {
            if (auto* errors = std::get_if<Errors>(&value.payload)) {
                if (!errors->values.empty())
                    return finish(a, std::move(errors->values));
                return advance(a, E::DropImport, Action::drop_import);
            }
        }
        auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload);
        if (!receipt)
            return {Code::invalid};
        if (receipt->status != Status::ok) {
            switch (value.action) {
            case Action::revoke:
            case Action::unmount:
            case Action::withdraw_surface:
            case Action::unregister:
            case Action::mark_withdrawn:
                return finish(a, {"Rollback failed:\n" + receipt->detail});
            case Action::drop_import:
                return finish(a, {"Import cleanup failed:\n" + receipt->detail});
            default:
                return propagate(a, std::move(receipt->detail));
            }
        }
        switch (value.action) {
        case Action::prepare:
            return advance(a, E::BeginRetirement, Action::begin_retirement);
        case Action::revoke:
            return advance(a, E::Unmount, Action::unmount);
        case Action::unmount:
            return advance(a, E::WithdrawSurface, Action::withdraw_surface);
        case Action::withdraw_surface:
            return advance(a, E::Unregister, Action::unregister);
        case Action::unregister:
            return advance(a, E::MarkWithdrawn, Action::mark_withdrawn);
        case Action::mark_withdrawn:
            return advance(a, E::CloseStack, Action::close_stack);
        case Action::drop_import:
            return a.scope ? advance(a, E::InspectRegistration, Action::inspect_registration)
                           : finish(a);
        case Action::close_registration:
            return finish(a);
        default:
            return {Code::invalid};
        }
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
