#pragma once
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_registry.hpp"
#include "recovery_request.hpp"
#include "recovery_budget.hpp"
#include "recovery_policy.hpp"
#include "../detail/serial_number.hpp"
#include "pal_native/storage/owner.hpp"
#include <limits>
#if __has_include(<flux_foundry/memory/inplace_t.h>)
#include <flux_foundry/memory/inplace_t.h>
#else
#include <memory/inplace_t.h>
#endif

namespace pal::native_v1::model {
// A host incarnation is a value identity, not shared object ownership.
// Never reuse an ID (including after host teardown). This counter is cold:
// one allocation-free mint per model host, no atomic on each comparison.
class RecoveryOwnerId final {
    std::uint64_t value_;
    explicit RecoveryOwnerId(std::uint64_t value) noexcept : value_(value) {}

  public:
    static std::optional<RecoveryOwnerId> mint() noexcept {
        static ::pal::native_v1::detail::SerialNumber owners;
        if (auto id = owners.next())
            return RecoveryOwnerId(*id);
        return {};
    }
    [[nodiscard]] std::uint64_t value() const noexcept {
        return value_;
    }
    friend bool operator==(RecoveryOwnerId, RecoveryOwnerId) noexcept = default;
};

// Minted on the FF owner for a catalogue terminal or standalone LENGTH. The
// generation is retained independently of the retired registry's active
// endpoint index, as are the exact initial request and semantic response.
class RecoveryBinding final {
    RecoveryOwnerId owner_;
    BoundService service_;
    std::string endpoint_;
    Generate origin_;
    ir::ResponseRef root_;
    // Request, budget proof and the optional settled response always refer
    // to one admission. A continuation starts a fresh publication.
    struct Admission {
        ir::RequestRef request;
        budget::RecoveryFactsRef facts;
        std::optional<ir::ResponseRef> settled{};
    };
    std::optional<LeftAccess> original_left_;
    std::optional<budget::Limits> budget_limits_;
    std::optional<HostRecoveryRules> policy_rules_;
    bool catalogue_owned_;
    mutable flux_foundry::inplace_t<Admission> admitted_;
    mutable std::unique_ptr<recovery::BudgetAttempt> budget_attempt_;
    mutable std::uint64_t latest_probe_ = 0;
    // Only the originating FF lane marks or reads this payload guard. The
    // interpreter may compare the immutable root but never read join state.
    mutable bool physically_joined_ = false, transforming_ = false;
    mutable std::uint64_t active_ticket_ = 0, latest_ticket_ = 0;
    mutable std::vector<ir::ResponseRef> recognized_;

    bool recognizes(ir::ResponseRef value) const noexcept {
        return value && (value == root_ || std::find(recognized_.begin(), recognized_.end(),
                                                     value) != recognized_.end());
    }

  public:
    RecoveryBinding(RecoveryOwnerId owner, BoundService service, std::string endpoint,
                    Generate origin, ir::ResponseRef root,
                    std::optional<budget::RecoverySeed> seed = {},
                    std::optional<LeftAccess> left = {})
        : owner_(owner), service_(transfer::move(service)), endpoint_(transfer::move(endpoint)),
          origin_(transfer::move(origin)), root_(transfer::move(root)),
          original_left_(transfer::move(left)),
          budget_limits_(seed ? std::optional<budget::Limits>(seed->limits) : std::nullopt),
          policy_rules_(seed && seed->facts ? seed->facts->rules : std::nullopt),
          catalogue_owned_(seed && seed->facts && seed->facts->context),
          admitted_(Admission{origin_.request, seed ? std::exchange(seed->facts, {})
                                                    : budget::RecoveryFactsRef{}}) {}
    bool belongs(RecoveryOwnerId owner, std::string_view endpoint) const noexcept {
        return owner_ == owner && endpoint_ == endpoint && bool(service_) && bool(root_) &&
               physically_joined_;
    }
    void joined() const noexcept {
        physically_joined_ = true;
    }
    bool can_start(std::uint64_t ticket, ir::ResponseRef previous) const noexcept {
        return physically_joined_ && !active_ticket_ && !transforming_ &&
               (!budget_attempt_ ||
                budget_attempt_->state() != recovery::BudgetAttempt::State::Counting) &&
               (!budget_attempt_ ||
                budget_attempt_->state() != recovery::BudgetAttempt::State::Joined) &&
               ticket > latest_ticket_ && recognizes(transfer::move(previous));
    }
    bool begin(std::uint64_t ticket, ir::ResponseRef previous,
               ir::RequestRef request) const noexcept {
        if (!request || !can_start(ticket, transfer::move(previous)) ||
            !owns_candidate(ticket, request))
            return false;
        auto facts = admitted_.get().facts && budget_attempt_ ? budget_attempt_->facts()
                                                              : admitted_.get().facts;
        admitted_.emplace(Admission{transfer::move(request), transfer::move(facts)});
        active_ticket_ = latest_ticket_ = ticket;
        return true;
    }
    std::optional<recovery_policy::Input>
    policy(recovery_policy::Selection selection) const noexcept {
        if (!policy_rules_) {
            if (auto* legacy = std::get_if<recovery_policy::Input>(&selection))
                return *legacy;
            return {};
        }
        auto* intent = std::get_if<recovery_policy::Intent>(&selection);
        if (!intent || !origin_.request)
            return {};
        auto rules = *policy_rules_;
        auto requested = origin_.request->policy.max_output_tokens;
        if (intent->authorized_ceiling) {
            rules.endpoint_default = *intent->authorized_ceiling;
            rules.upper =
                std::min(rules.upper ? rules.upper : requested, *intent->authorized_ceiling);
        }
        return recovery_policy::Input{rules.enabled,
                                      intent->explicit_present,
                                      intent->explicit_truthy,
                                      intent->explicit_true,
                                      requested,
                                      rules.endpoint_default,
                                      rules.upper,
                                      rules.continuations};
    }
    bool has_budget() const noexcept {
        return bool(admitted_.get().facts) && bool(budget_limits_);
    }
    bool owns_candidate(std::uint64_t submit, ir::RequestRef request) const noexcept {
        return !has_budget() ||
               (budget_attempt_ &&
                budget_attempt_->state() == recovery::BudgetAttempt::State::Consumed &&
                budget_attempt_->ticket() + 1 == submit && budget_attempt_->request() == request);
    }
    std::variant<std::monostate, Failure> prepare_budget(std::uint64_t ticket,
                                                         std::uint64_t attempt, std::uint64_t upper,
                                                         ir::ResponseRef previous) const {
        if (!has_budget() || !can_start(ticket, previous) || ticket <= latest_probe_ ||
            (budget_attempt_ && !budget_attempt_->terminal()))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "native recovery budget authority refused");
        auto built = recovery::compile_candidate(admitted_.get().request, previous, attempt != 0,
                                                 upper, attempt);
        if (auto* error = std::get_if<ir::Error>(&built))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                std::string(error->diagnostic));
        auto candidate = std::get<recovery::Candidate>(transfer::move(built));
        auto limits = *budget_limits_;
        limits.reserved_output = upper;
        limits.verify = true;
        auto planned = budget::recovery_plan(admitted_.get().facts, candidate.appended, limits);
        if (auto* error = std::get_if<ir::Error>(&planned))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                std::string(error->diagnostic));
        auto probe = storage::try_owner<recovery::BudgetAttempt>(
            ticket, attempt, upper, transfer::move(previous), transfer::move(candidate),
            std::get<budget::RecoveryPlan>(transfer::move(planned)));
        if (!probe)
            return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                "native recovery attempt allocation refused");
        latest_probe_ = ticket;
        budget_attempt_.reset(probe.release());
        return std::monostate{};
    }
    std::optional<budget::CountTerms> budget_terms(std::uint64_t ticket) const noexcept {
        return budget_attempt_ && budget_attempt_->ticket() == ticket ? budget_attempt_->terms()
                                                                      : std::nullopt;
    }
    ir::RequestRef budget_request(std::uint64_t ticket) const noexcept {
        return budget_attempt_ && budget_attempt_->ticket() == ticket ? budget_attempt_->request()
                                                                      : ir::RequestRef{};
    }
    bool budget_report(std::uint64_t ticket, budget::Tokens count) const noexcept {
        return budget_attempt_ && budget_attempt_->report(ticket, count);
    }
    bool budget_failed(std::uint64_t ticket, Failure error) const {
        return budget_attempt_ && budget_attempt_->failed(ticket, transfer::move(error));
    }
    bool budget_joined(std::uint64_t ticket) const noexcept {
        return budget_attempt_ && budget_attempt_->joined(ticket);
    }
    recovery::BudgetResult settle_budget(std::uint64_t ticket, bool cancelled = false) const {
        if (!budget_attempt_)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "missing native recovery budget");
        return budget_attempt_->settle(ticket, cancelled);
    }
    ir::Result<recovery::Candidate> candidate(std::uint64_t ticket, std::uint64_t attempt,
                                              std::uint64_t upper, ir::ResponseRef previous) const {
        if (!can_start(ticket, previous))
            return ir::Error{ir::ErrorKind::schema, "native recovery candidate authority refused"};
        if (has_budget()) {
            auto approved = budget_attempt_
                                ? budget_attempt_->consume(ticket, attempt, upper, previous)
                                : std::nullopt;
            if (!approved)
                return ir::Error{ir::ErrorKind::schema,
                                 "native recovery candidate not budget admitted"};
            return *transfer::move(approved);
        }
        return recovery::compile_candidate(admitted_.get().request, transfer::move(previous),
                                           attempt != 0, upper, attempt);
    }
    bool accept(std::uint64_t ticket, ir::ResponseRef value) const {
        if (!value || !active_ticket_ || ticket != active_ticket_ || admitted_.get().settled)
            return false;
        admitted_.get().settled.emplace(value);
        if (!recognizes(value))
            recognized_.push_back(transfer::move(value));
        return true;
    }
    bool finish(std::uint64_t ticket) const noexcept {
        if (!active_ticket_ || ticket != active_ticket_)
            return false;
        active_ticket_ = 0;
        return true;
    }
    bool
    begin_transform(lease::access::shared_access<RecoveryTransform const> access) const noexcept {
        if (!physically_joined_ || active_ticket_ || transforming_ ||
            (budget_attempt_ && !budget_attempt_->terminal()))
            return false;
        auto accepted = [this](ir::ResponseRef response) {
            return recognizes(transfer::move(response));
        };
        bool admitted =
            !access->retained.empty() &&
            std::ranges::all_of(access->retained, accepted, &RecoveryFragment::response) &&
            std::ranges::all_of(access->discarded, accepted, &RecoveryFragment::response);
        transforming_ = admitted;
        return admitted;
    }
    bool finish_transform(ir::ResponseRef value) const {
        if (!transforming_ || active_ticket_ || !physically_joined_)
            return false;
        transforming_ = false;
        if (value && !recognizes(value))
            recognized_.push_back(transfer::move(value));
        return true;
    }
    bool physical_effect_open() const noexcept {
        return active_ticket_ != 0 || transforming_ ||
               (budget_attempt_ &&
                budget_attempt_->state() == recovery::BudgetAttempt::State::Counting);
    }
    bool pending_probe(std::uint64_t ticket) const noexcept {
        return budget_attempt_ && budget_attempt_->ticket() == ticket &&
               (budget_attempt_->state() == recovery::BudgetAttempt::State::Counting ||
                budget_attempt_->state() == recovery::BudgetAttempt::State::Joined);
    }
    bool settled_generation(std::uint64_t ticket, ir::ResponseRef response) const noexcept {
        return physically_joined_ && !active_ticket_ && latest_ticket_ == ticket &&
               admitted_.get().settled && *admitted_.get().settled == response;
    }
    bool catalogue_owned() const noexcept {
        return catalogue_owned_;
    }
    std::uint64_t generation_call_id() const noexcept {
        return admitted_.get().facts ? admitted_.get().facts->generation_call : 0;
    }
    std::uint64_t catalogue_generation() const noexcept {
        if (!admitted_.get().facts || !admitted_.get().facts->context)
            return 0;
        auto const* policy = &admitted_.get().facts->context->guard.pin.policy()->catalog;
        return *policy ? (*policy)->generation : 0;
    }
    std::string catalogue_model() const {
        return admitted_.get().facts && admitted_.get().facts->context
                   ? admitted_.get().facts->context->guard.pin.policy()->target.model
                   : std::string{};
    }
    budget::UsagePrefix usage_prefix() const noexcept {
        return admitted_.get().facts ? admitted_.get().facts->usage : budget::UsagePrefix{};
    }
    bool root_matches(ir::ResponseRef value) const noexcept {
        return bool(root_) && root_ == value;
    }
    BoundService service() const noexcept {
        return service_;
    }
    ir::RequestRef origin() const noexcept {
        return origin_.request;
    }
    std::optional<LeftAccess> original_left() const {
        return original_left_;
    }
    std::string_view endpoint() const noexcept {
        return endpoint_;
    }
};
}
