#pragma once
#include "../include/pal_native/transfer.hpp"
#include "recovery_policy.hpp"
#include "pal_native/model_types.hpp"
#include <limits>
#define SM_DEF "recovery_transaction_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::recovery {
struct Machine final : jacquard::ModelRecoveryTransactionPhase::Machine<Machine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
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
    std::optional<RecoveryFragment> current_;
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
    using FragmentView = lease::access::shared_access<RecoveryFragment const>;
    static bool valid(FragmentView value) noexcept {
        if (!value->response || value->attempt_ids.empty())
            return false;
        for (std::size_t i = 0; i < value->attempt_ids.size(); ++i) {
            if (value->attempt_ids[i].empty())
                return false;
            for (std::size_t j = 0; j < i; ++j)
                if (value->attempt_ids[i] == value->attempt_ids[j])
                    return false;
        }
        return true;
    }
    static bool duplicate(RecoveryFragment const* prior, FragmentView value) noexcept {
        if (prior->response == value->response)
            return true;
        for (auto id = prior->attempt_ids.cbegin(); id != prior->attempt_ids.cend(); ++id)
            for (std::size_t i = 0; i < value->attempt_ids.size(); ++i)
                if (value->attempt_ids[i] == *id)
                    return true;
        return false;
    }
    bool fresh(FragmentView value) const noexcept {
        if (!current_ || duplicate(&*current_, value))
            return false;
        for (auto item = retained_.cbegin(); item != retained_.cend(); ++item)
            if (duplicate(&*item, value))
                return false;
        for (auto item = discarded_.cbegin(); item != discarded_.cend(); ++item)
            if (duplicate(&*item, value))
                return false;
        return true;
    }
    bool valid_fresh(lease::access::shared_access<RecoveryFragment const> value) const noexcept {
        // One root for both predicates; full-expression temporaries would
        // otherwise retain two independent lineages over the same fragment.
        return valid(value) && fresh(transfer::move(value));
    }
    static bool committed(ir::ResponseRef value) noexcept {
        return recovery_policy::response_committed_tools(transfer::move(value));
    }
    Step invalid() const noexcept {
        return {Action::invalid, ticket_, continuations_, policy_.upper};
    }

  public:
    Transaction(recovery_policy::Input policy, RecoveryFragment first, bool allow_discarded_retry)
        : policy_(recovery_policy::compile(policy)), current_(transfer::move(first)) {
        // Reserve enough exact tickets for all permitted effects without
        // unsigned wrap or a later ambiguous admission receipt.
        if (!valid(lease::access::make_ro(std::as_const(*current_))) ||
            current_->response->finish_reason != ir::Finish::length ||
            policy_.continuations > (std::numeric_limits<std::uint64_t>::max() - 16) / 4) {
            advance<Event::Abort>(Action::aborted);
        } else if (committed(current_->response)) {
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
            discarded_.push_back(*current_);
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
        current_.emplace(transfer::move(value));
        bool keep = committed(current_->response);
        if (!keep && current_->response->finish_reason == ir::Finish::length)
            return advance<Event::Truncated>(Action::sanitize_fragment);
        retained_.push_back(*current_);
        return advance<Event::Final>(keep ? Action::merge_committed : Action::merge_success);
    }
    Step sanitized(std::uint64_t ticket, RecoveryFragment value) {
        if (!exact(ticket) || !valid(lease::access::make_ro(std::as_const(value))) ||
            (phase_.state() != State::SanitizingOnly && phase_.state() != State::Sanitizing) ||
            value.response->message.message_id != current_->response->message.message_id ||
            value.response->finish_reason != ir::Finish::length ||
            value.attempt_ids != current_->attempt_ids)
            return invalid();
        current_.emplace(transfer::move(value));
        if (phase_.state() == State::SanitizingOnly)
            return advance<Event::SanitizedOnly>(Action::complete);
        retained_.push_back(*current_);
        if (continuations_ < policy_.continuations)
            return advance<Event::OfferContinuation>(Action::probe_continuation);
        return advance<Event::Exhausted>(Action::merge_exhausted);
    }
    std::optional<RecoveryTransform> transform(std::uint64_t ticket) const {
        if (!exact(ticket))
            return {};
        if (phase_.state() == State::Sanitizing || phase_.state() == State::SanitizingOnly)
            return RecoveryTransform{RecoveryOperation::sanitize, {*current_}, {}};
        if (phase_.state() == State::Merging)
            return RecoveryTransform{RecoveryOperation::merge, retained_, discarded_};
        return {};
    }
    Step merged(std::uint64_t ticket, RecoveryFragment value) {
        if (!exact(ticket) || !valid(lease::access::make_ro(std::as_const(value))) ||
            phase_.state() != State::Merging || retained_.empty() ||
            value.response->message.message_id != retained_.front().response->message.message_id)
            return invalid();
        current_.emplace(transfer::move(value));
        retained_.clear();
        discarded_.clear();
        return advance<Event::Merged>(Action::complete);
    }
    Step abort(std::uint64_t ticket) noexcept {
        if (!exact(ticket) || phase_.state() == State::Completed ||
            phase_.state() == State::Aborted)
            return invalid();
        current_.reset();
        retained_.clear();
        discarded_.clear();
        return advance<Event::Abort>(Action::aborted);
    }
    ir::ResponseRef current_response() const noexcept {
        return current_ ? current_->response : ir::ResponseRef{};
    }
    std::vector<std::string> current_attempt_ids() const {
        return current_ ? current_->attempt_ids : std::vector<std::string>{};
    }
    bool escalated() const noexcept {
        return escalation_submitted_;
    }
};
}
