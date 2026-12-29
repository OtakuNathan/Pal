#pragma once
#include "../include/pal_native/read_range.hpp"
#include "../include/pal_native/transfer.hpp"
#include <lease/lease.hpp>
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
        Step advance(E event, Action action, Status status, Result result, std::string detail,
                     std::vector<std::string> errors) {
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
                         {member, membership, result, transfer::move(errors)},
                         transfer::move(detail)};
            phase = *updated_phase;
            lease::access::make_rw(pending).assign(transfer::move(updated));
            return pending;
        }
        Step advance(E event, Action action) {
            return advance(transfer::move(event), transfer::move(action), Status::ok, Result::none,
                           {}, {});
        }

        Step advance(E event, Action action, Status status, Result result, std::string detail) {
            return advance(transfer::move(event), transfer::move(action), transfer::move(status),
                           transfer::move(result), transfer::move(detail), {});
        }

        Step finish(Status status, Result result, std::string detail) {
            return advance(E::Finish, Action::done, status, result, transfer::move(detail));
        }
        Step propagate(std::string detail) {
            return finish(Status::error, Result::propagate, transfer::move(detail));
        }
        Step settle(Settle value) {
            if (pending.sequence != value.sequence || pending.action != value.action ||
                pending.target != value.target || phase == S::Done)
                return {Code::stale};
            if (pending.sequence == std::numeric_limits<std::uint64_t>::max())
                return {Code::exhausted};
            if (value.action == Action::cleanup) {
                if (auto* errors = std::get_if<Errors>(&value.payload)) {
                    if (errors->values.empty())
                        return advance(E::Finalize, Action::finalize);
                    diagnostic.assign(plugin_attach::join(errors->values, fresh ? "; " : "\n"));
                    if (member == Member::generation)
                        return advance(E::Retain, Action::retain_failure, Status::ok, Result::none,
                                       {}, std::get<Errors>(transfer::move(value).payload).values);
                    return advance(E::CleanupFailed, Action::publish_cleanup_failed, Status::ok,
                                   Result::none, diagnostic);
                }
            }
            if (!std::holds_alternative<plugin_attach::CallbackReceipt>(value.payload))
                return {Code::invalid};
            auto action = value.action;
            auto receipt = std::get<plugin_attach::CallbackReceipt>(transfer::move(value).payload);
            bool ok = receipt.status == Status::ok;
            switch (action) {
            case Action::preflight:
            case Action::withdraw:
                if (!ok) {
                    diagnostic.assign(transfer::move(receipt).detail);
                    return advance(E::Resume, Action::resume);
                }
                return action == Action::preflight ? advance(E::Withdraw, Action::withdraw)
                                                   : advance(E::Commit, Action::commit);
            case Action::resume:
                return ok ? advance(E::AttachedError, Action::publish_attached_error, Status::ok,
                                    Result::none, diagnostic)
                          : propagate(transfer::move(receipt).detail);
            case Action::commit:
                return ok ? advance(E::MarkDetached, Action::mark_detached)
                          : propagate(transfer::move(receipt).detail);
            case Action::mark_detached:
                if (!ok)
                    return propagate(transfer::move(receipt).detail);
                return member == Member::vacant ? finish(Status::ok, Result::operation, {})
                                                : advance(E::Cleanup, Action::cleanup);
            case Action::cleanup:
                if (!ok)
                    return propagate(transfer::move(receipt).detail);
                return {Code::invalid};
            case Action::retain_failure:
                return ok ? advance(E::CleanupFailed, Action::publish_cleanup_failed, Status::ok,
                                    Result::none, diagnostic)
                          : propagate(transfer::move(receipt).detail);
            case Action::publish_attached_error:
            case Action::publish_cleanup_failed:
                return ok ? finish(Status::error, Result::operation, {})
                          : propagate(transfer::move(receipt).detail);
            case Action::finalize:
                if (ok)
                    return finish(Status::ok, Result::operation, {});
                if (fresh)
                    return advance(E::CleanupFailed, Action::publish_cleanup_failed, Status::ok,
                                   Result::none, transfer::move(receipt).detail);
                return propagate(transfer::move(receipt).detail);
            case Action::done:
                return {Code::stale};
            }
            return {Code::invalid};
        }
    };
    std::map<std::uint64_t, Attempt> attempts_;
    std::uint64_t next_ = 1;

  public:
    [[nodiscard]] Step begin(Begin value) {
        if (!value.correlation || static_cast<unsigned>(value.member) > 2 ||
            (value.member == Member::vacant) != (!value.membership) ||
            (value.cleanup_started && value.member != Member::generation) ||
            read_range::any(attempts_.begin(), attempts_.end(), [input = &value](auto const* row) {
                return row->second.correlation == input->correlation ||
                       row->second.id == input->id ||
                       (input->membership && row->second.membership == input->membership);
            }))
            return {Code::invalid};
        if (value.member == Member::generation && !value.record)
            return {Code::invalid};
        if (next_ == std::numeric_limits<std::uint64_t>::max())
            return {Code::exhausted};
        auto ticket = next_++;
        bool record = value.record;
        auto member = value.member;
        auto membership = value.membership;
        bool fresh = member == Member::generation && !value.cleanup_started;
        Attempt a{value.correlation, transfer::move(value).id, member, membership, fresh};
        a.pending.ticket = ticket;
        auto found = attempts_.emplace(ticket, transfer::move(a)).first;
        if (member == Member::vacant)
            return record ? found->second.advance(E::MarkDetached, Action::mark_detached)
                          : found->second.finish(Status::not_found, Result::operation, {});
        if (found->second.fresh)
            return found->second.advance(E::Check, Action::preflight);
        return found->second.advance(E::Cleanup, Action::cleanup);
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
