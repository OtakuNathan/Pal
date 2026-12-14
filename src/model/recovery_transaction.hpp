#pragma once
#include "recovery_policy.hpp"
#include "pal_native/model_types.hpp"
#include <limits>
#define SM_DEF "recovery_transaction_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::recovery {
struct Machine final : jacquard::ModelRecoveryTransactionPhase::Machine<Machine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Machine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Machine::validate_rulebook());

enum class Action : std::uint8_t {
    invalid,
    original,
    sanitize_only,
    probe_escalation,
    sanitize_fragment,
    probe_continuation,
    submit_escalation,
    submit_continuation,
    merge_success,
    merge_committed,
    merge_exhausted,
    complete,
    aborted
};
struct Ticket {
    std::uint64_t value;
};
struct Step {
    Action action;
    std::uint64_t ticket, attempt, upper;
};

// One logical recovery owns all accepted pins. External effect executors
// receive exact tickets, never mutable fragment access or a retry decision.
class Transaction {
    using State = Machine::State;
    using Event = Machine::Event;
    Machine phase_;
    recovery_policy::Decision policy_;
    RecoveryFragment current_;
    std::vector<RecoveryFragment> retained_, discarded_;
    std::uint64_t ticket_ = 1, continuations_ = 0;
    Action action_ = Action::invalid;
    bool escalation_submitted_ = false;

    template <Event E> Step advance(Action action) noexcept {
        if (ticket_ == std::numeric_limits<std::uint64_t>::max() || !phase_.dispatch<E>())
            std::terminate();
        ++ticket_;
        action_ = action;
        return step();
    }
    bool exact(std::uint64_t ticket) const noexcept {
        return ticket == ticket_;
    }
    static bool valid(lease::access::shared_access<RecoveryFragment const> value) noexcept {
        return value.read([](RecoveryFragment const& fragment) {
            if (!fragment.response || fragment.attempt_ids.empty())
                return false;
            for (auto at = fragment.attempt_ids.begin(); at != fragment.attempt_ids.end(); ++at)
                if (at->empty() || std::find(fragment.attempt_ids.begin(), at, *at) != at)
                    return false;
            return true;
        });
    }
    bool fresh(lease::access::shared_access<RecoveryFragment const> value) const noexcept {
        return value.read([this](RecoveryFragment const& fragment) {
            auto duplicate = [&](RecoveryFragment const& prior) {
                return prior.response == fragment.response ||
                       std::any_of(prior.attempt_ids.begin(), prior.attempt_ids.end(),
                                   [&](auto const& id) {
                                       return std::find(fragment.attempt_ids.begin(),
                                                        fragment.attempt_ids.end(),
                                                        id) != fragment.attempt_ids.end();
                                   });
            };
            return !duplicate(current_) &&
                   !std::any_of(retained_.begin(), retained_.end(), duplicate) &&
                   !std::any_of(discarded_.begin(), discarded_.end(), duplicate);
        });
    }
    bool valid_fresh(lease::access::shared_access<RecoveryFragment const> value) const noexcept {
        // One root for both predicates; full-expression temporaries would
        // otherwise retain two independent lineages over the same fragment.
        return valid(value) && fresh(std::move(value));
    }
    static bool committed(ir::ResponseRef value) noexcept {
        return recovery_policy::response_committed_tools(std::move(value));
    }
    Step invalid() const noexcept {
        return {Action::invalid, ticket_, continuations_, policy_.upper};
    }

  public:
    Transaction(recovery_policy::Input policy, RecoveryFragment first, bool allow_discarded_retry)
        : policy_(recovery_policy::compile(policy)), current_(std::move(first)) {
        // Reserve enough exact tickets for all permitted effects without
        // unsigned wrap or a later ambiguous admission receipt.
        if (!valid(lease::access::make_ro(std::as_const(current_))) ||
            current_.response->finish_reason != ir::Finish::length ||
            policy_.continuations > (std::numeric_limits<std::uint64_t>::max() - 16) / 4) {
            advance<Event::Abort>(Action::aborted);
        } else if (committed(current_.response)) {
            advance<Event::KeepOriginal>(Action::original);
        } else if (!policy_.enabled) {
            advance<Event::Disabled>(Action::sanitize_only);
        } else if (allow_discarded_retry && policy.requested < policy_.upper) {
            advance<Event::OfferEscalation>(Action::probe_escalation);
        } else {
            advance<Event::KeepFragment>(Action::sanitize_fragment);
        }
    }
    Transaction(Transaction const&) = delete;
    Transaction& operator=(Transaction const&) = delete;

    Step step() const noexcept {
        auto attempt = continuations_;
        if (action_ == Action::probe_continuation)
            ++attempt;
        return {action_, ticket_, attempt, policy_.upper};
    }
    Step budget(std::uint64_t ticket, bool admitted) {
        if (!exact(ticket))
            return invalid();
        if (phase_.state() == State::ProbingEscalation) {
            if (!admitted)
                return advance<Event::RefuseEscalation>(Action::sanitize_fragment);
            discarded_.push_back(current_);
            escalation_submitted_ = true;
            return advance<Event::AdmitEscalation>(Action::submit_escalation);
        }
        if (phase_.state() != State::ProbingContinuation)
            return invalid();
        if (!admitted)
            return advance<Event::RefuseContinuation>(Action::merge_exhausted);
        if (continuations_ >= policy_.continuations)
            return invalid();
        ++continuations_;
        return advance<Event::AdmitContinuation>(Action::submit_continuation);
    }
    Step accepted(std::uint64_t ticket, RecoveryFragment value) {
        if (!exact(ticket) || !valid_fresh(lease::access::make_ro(std::as_const(value))) ||
            (phase_.state() != State::AwaitingEscalation &&
             phase_.state() != State::AwaitingContinuation))
            return invalid();
        current_ = std::move(value);
        bool keep = committed(current_.response);
        if (!keep && current_.response->finish_reason == ir::Finish::length)
            return advance<Event::Truncated>(Action::sanitize_fragment);
        retained_.push_back(current_);
        return advance<Event::Final>(keep ? Action::merge_committed : Action::merge_success);
    }
    Step sanitized(std::uint64_t ticket, RecoveryFragment value) {
        if (!exact(ticket) || !valid(lease::access::make_ro(std::as_const(value))) ||
            (phase_.state() != State::SanitizingOnly && phase_.state() != State::Sanitizing) ||
            value.response->message.message_id != current_.response->message.message_id ||
            value.response->finish_reason != ir::Finish::length ||
            value.attempt_ids != current_.attempt_ids)
            return invalid();
        current_ = std::move(value);
        if (phase_.state() == State::SanitizingOnly)
            return advance<Event::SanitizedOnly>(Action::complete);
        retained_.push_back(current_);
        if (continuations_ < policy_.continuations)
            return advance<Event::OfferContinuation>(Action::probe_continuation);
        return advance<Event::Exhausted>(Action::merge_exhausted);
    }
    std::optional<RecoveryTransform> transform(std::uint64_t ticket) const {
        if (!exact(ticket))
            return {};
        if (phase_.state() == State::Sanitizing || phase_.state() == State::SanitizingOnly)
            return RecoveryTransform{RecoveryOperation::sanitize, {current_}, {}};
        if (phase_.state() == State::Merging)
            return RecoveryTransform{RecoveryOperation::merge, retained_, discarded_};
        return {};
    }
    Step merged(std::uint64_t ticket, RecoveryFragment value) {
        if (!exact(ticket) || !valid(lease::access::make_ro(std::as_const(value))) ||
            phase_.state() != State::Merging || retained_.empty() ||
            value.response->message.message_id != retained_.front().response->message.message_id)
            return invalid();
        current_ = std::move(value);
        retained_.clear();
        discarded_.clear();
        return advance<Event::Merged>(Action::complete);
    }
    Step abort(std::uint64_t ticket) noexcept {
        if (!exact(ticket) || phase_.state() == State::Completed ||
            phase_.state() == State::Aborted)
            return invalid();
        current_ = {};
        retained_.clear();
        discarded_.clear();
        return advance<Event::Abort>(Action::aborted);
    }
    ir::ResponseRef current_response() const noexcept {
        return current_.response;
    }
    std::vector<std::string> current_attempt_ids() const {
        return current_.attempt_ids;
    }
    bool escalated() const noexcept {
        return escalation_submitted_;
    }
};
}
