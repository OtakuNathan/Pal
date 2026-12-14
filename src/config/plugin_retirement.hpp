#pragma once
#include "plugin_attach.hpp"
#define SM_DEF "plugin_retirement_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::plugin_retirement {
using Code = plugin_attach::Code;
using Status = plugin_attach::Status;
using Number = plugin_attach::Number;
using Phase = jacquard::PluginRetirementPhase;
using S = Phase::State;
using E = Phase::Event;
enum class Member { vacant, generation, rollback };
enum class Action {
    done,
    preflight,
    withdraw,
    resume,
    commit,
    mark_detached,
    cleanup,
    retain_failure,
    publish_attached_error,
    publish_cleanup_failed,
    finalize
};
enum class Result { none, operation, propagate };
struct Begin {
    std::uint64_t correlation;
    std::string id;
    Member member;
    std::uint64_t membership;
    bool record, cleanup_started;
};
struct Detail {
    Member member = Member::vacant;
    std::uint64_t membership = 0;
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
struct Errors {
    std::vector<std::string> values;
};
using Payload = std::variant<plugin_attach::CallbackReceipt, Errors>;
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
        Member member;
        std::uint64_t membership;
        bool fresh;
        S phase = S::Start;
        Step pending{};
        std::string diagnostic{};
    };
    std::map<std::uint64_t, Attempt> attempts_;
    std::uint64_t next_ = 1;
    static Step advance(Attempt& a, E event, Action action, Status status = Status::ok,
                        Result result = Result::none, std::string diagnostic = {},
                        std::vector<std::string> errors = {}) {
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
                     {a.member, a.membership, result, std::move(errors)},
                     std::move(diagnostic)};
        return a.pending;
    }
    static Step finish(Attempt& a, Status status, Result result = Result::operation,
                       std::string diagnostic = {}) {
        return advance(a, E::Finish, Action::done, status, result, std::move(diagnostic));
    }
    static Step propagate(Attempt& a, std::string diagnostic) {
        return finish(a, Status::error, Result::propagate, std::move(diagnostic));
    }

  public:
    [[nodiscard]] Step begin(Begin value) {
        if (!value.correlation || static_cast<unsigned>(value.member) > 2 ||
            (value.member == Member::vacant) != (!value.membership) ||
            (value.cleanup_started && value.member != Member::generation) ||
            std::ranges::any_of(attempts_, [&](auto const& row) {
                return row.second.correlation == value.correlation || row.second.id == value.id ||
                       (value.membership && row.second.membership == value.membership);
            }))
            return {Code::invalid};
        if (value.member == Member::generation && !value.record)
            return {Code::invalid};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        Attempt a{value.correlation, std::move(value.id), value.member, value.membership,
                  value.member == Member::generation && !value.cleanup_started};
        a.pending.ticket = ticket;
        auto found = attempts_.emplace(ticket, std::move(a)).first;
        auto& current = found->second;
        if (value.member == Member::vacant)
            return value.record ? advance(current, E::MarkDetached, Action::mark_detached)
                                : finish(current, Status::not_found);
        if (current.fresh)
            return advance(current, E::Check, Action::preflight);
        return advance(current, E::Cleanup, Action::cleanup);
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
        if (value.action == Action::cleanup) {
            if (auto* errors = std::get_if<Errors>(&value.payload)) {
                if (errors->values.empty())
                    return advance(a, E::Finalize, Action::finalize);
                a.diagnostic = plugin_attach::join(errors->values, a.fresh ? "; " : "\n");
                if (a.member == Member::generation)
                    return advance(a, E::Retain, Action::retain_failure, Status::ok, Result::none,
                                   {}, std::move(errors->values));
                return advance(a, E::CleanupFailed, Action::publish_cleanup_failed, Status::ok,
                               Result::none, a.diagnostic);
            }
        }
        auto* receipt = std::get_if<plugin_attach::CallbackReceipt>(&value.payload);
        if (!receipt)
            return {Code::invalid};
        bool ok = receipt->status == Status::ok;
        switch (value.action) {
        case Action::preflight:
        case Action::withdraw:
            if (!ok) {
                a.diagnostic = std::move(receipt->detail);
                return advance(a, E::Resume, Action::resume);
            }
            return value.action == Action::preflight ? advance(a, E::Withdraw, Action::withdraw)
                                                     : advance(a, E::Commit, Action::commit);
        case Action::resume:
            return ok ? advance(a, E::AttachedError, Action::publish_attached_error, Status::ok,
                                Result::none, a.diagnostic)
                      : propagate(a, std::move(receipt->detail));
        case Action::commit:
            return ok ? advance(a, E::MarkDetached, Action::mark_detached)
                      : propagate(a, std::move(receipt->detail));
        case Action::mark_detached:
            if (!ok)
                return propagate(a, std::move(receipt->detail));
            return a.member == Member::vacant ? finish(a, Status::ok)
                                              : advance(a, E::Cleanup, Action::cleanup);
        case Action::cleanup:
            if (!ok)
                return propagate(a, std::move(receipt->detail));
            return {Code::invalid};
        case Action::retain_failure:
            return ok ? advance(a, E::CleanupFailed, Action::publish_cleanup_failed, Status::ok,
                                Result::none, a.diagnostic)
                      : propagate(a, std::move(receipt->detail));
        case Action::publish_attached_error:
        case Action::publish_cleanup_failed:
            return ok ? finish(a, Status::error) : propagate(a, std::move(receipt->detail));
        case Action::finalize:
            if (ok)
                return finish(a, Status::ok);
            if (a.fresh)
                return advance(a, E::CleanupFailed, Action::publish_cleanup_failed, Status::ok,
                               Result::none, std::move(receipt->detail));
            return propagate(a, std::move(receipt->detail));
        case Action::done:
            return {Code::stale};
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
        // Unknown external effect receipts retain the exact attempt.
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
