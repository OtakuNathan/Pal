#pragma once
#include "pal_native/model_host_port.hpp"
#include "../model/compact_replay.hpp"
#include "../model/compact_admission.hpp"
#include "../model/request_policy.hpp"
#include "../model/retry_policy.hpp"
#include "../model/recovery_policy.hpp"
#include "../model/recovery_transaction.hpp"
#include "../model/recovery_binding.hpp"
#include "../model/recovery_grant.hpp"
#include <Python.h>
namespace portal::pal_live {
class CompactAdmission : public ::pal::native_v1::model::compact::Admission {
  public:
    using Admission::Admission;
};
// Detached pure transform capability. The Portal converter transfers it
// once into the FF model-host operation; the producer never exposes pins
// as Python response lists.
using RecoveryTicket = ::pal::native_v1::model::RecoveryClaimRef;
struct RecoveryCommand {
    std::optional<::pal::native_v1::model::HostRecoveryTransform> value;
    RecoveryTicket claim;
    bool bound = false;
};
struct RecoveryGenerationCommand {
    struct Payload {
        RecoveryTicket claim;
        std::uint64_t ticket, attempt, upper;
        ::pal::native_v1::ir::ResponseRef previous;
    };
    std::optional<Payload> value;
};
struct RecoveryBudgetProbeCommand {
    struct Payload {
        RecoveryTicket claim;
        std::uint64_t ticket, attempt, upper;
        ::pal::native_v1::ir::ResponseRef previous;
    };
    std::optional<Payload> value;
};
struct RecoveryBudgetFinishCommand {
    RecoveryTicket claim;
    std::uint64_t ticket = 0;
};
class RecoveryTransaction {
    using Binding = ::pal::native_v1::model::RecoveryBindingRef;
    using Action = ::pal::native_v1::model::recovery::Action;
    using Step = ::pal::native_v1::model::recovery::Step;
    using Ticket = ::pal::native_v1::model::recovery::Ticket;
    using Fragment = ::pal::native_v1::model::RecoveryFragment;
    std::string endpoint_;
    Binding binding_;
    std::optional<::pal::native_v1::model::RecoveryIssuer> issuer_{std::in_place, binding_};
    std::optional<::pal::native_v1::model::recovery_policy::Input> policy_;
    ::pal::native_v1::model::recovery::Transaction value_;
    std::uint64_t issued_ = 0, probe_issued_ = 0;
    Step settle(Step step) noexcept {
        if (step.action == Action::complete || step.action == Action::original ||
            step.action == Action::aborted) {
            issuer_.reset();
            binding_ = {};
        }
        return step;
    }
    static Fragment bound_first(Binding binding, std::string_view endpoint, Fragment first) {
        if (binding && (binding->endpoint() != endpoint || !binding->root_matches(first.response)))
            return {};
        return first;
    }

  public:
    RecoveryTransaction(std::string endpoint,
                        ::pal::native_v1::model::recovery_policy::Selection policy, Fragment first,
                        bool discard, Binding binding)
        : endpoint_(std::move(endpoint)), binding_(std::move(binding)),
          policy_(
              binding_
                  ? binding_->policy(policy)
                  : (std::holds_alternative<::pal::native_v1::model::recovery_policy::Input>(policy)
                         ? std::optional(
                               std::get<::pal::native_v1::model::recovery_policy::Input>(policy))
                         : std::nullopt)),
          value_(policy_.value_or(::pal::native_v1::model::recovery_policy::Input{}),
                 policy_ ? bound_first(binding_, endpoint_, std::move(first)) : Fragment{},
                 discard) {
        (void)settle(value_.step());
    }
    Step step() const noexcept {
        return value_.step();
    }
    Step budget(Ticket ticket, bool allowed) {
        return value_.budget(ticket.value, allowed);
    }
    Step accepted(Ticket ticket, Fragment value) {
        if (binding_ && issued_ != ticket.value) {
            auto step = value_.step();
            step.action = Action::invalid;
            return step;
        }
        return value_.accepted(ticket.value, std::move(value));
    }
    Step sanitized(Ticket ticket, Fragment value) {
        return settle(value_.sanitized(ticket.value, std::move(value)));
    }
    Step merged(Ticket ticket, Fragment value) {
        return settle(value_.merged(ticket.value, std::move(value)));
    }
    Step abort(Ticket ticket) noexcept {
        return settle(value_.abort(ticket.value));
    }
    RecoveryCommand transform(Ticket ticket) {
        auto command = value_.transform(ticket.value);
        if (!command || endpoint_.empty())
            return {};
        return RecoveryCommand{
            ::pal::native_v1::model::HostRecoveryTransform{endpoint_, std::move(*command), {}},
            issuer_ ? issuer_->issue() : RecoveryTicket{}, bool(binding_)};
    }
    RecoveryBudgetProbeCommand probe(Ticket ticket) {
        auto step = value_.step();
        if (!binding_ || step.ticket != ticket.value || probe_issued_ == ticket.value ||
            (step.action != Action::probe_escalation && step.action != Action::probe_continuation))
            return {};
        probe_issued_ = ticket.value;
        return RecoveryBudgetProbeCommand{RecoveryBudgetProbeCommand::Payload{
            issuer_->issue(), step.ticket, step.attempt, step.upper, value_.current_response()}};
    }
    RecoveryBudgetFinishCommand finish_probe(Ticket ticket) {
        auto step = value_.step();
        if (!binding_ || step.ticket != ticket.value || probe_issued_ != ticket.value ||
            (step.action != Action::probe_escalation && step.action != Action::probe_continuation))
            return {};
        return RecoveryBudgetFinishCommand{issuer_->issue(), step.ticket};
    }
    RecoveryGenerationCommand permit(Ticket ticket) {
        auto step = value_.step();
        if (!binding_ || step.ticket != ticket.value || issued_ == ticket.value ||
            (step.action != Action::submit_escalation &&
             step.action != Action::submit_continuation))
            return {};
        issued_ = ticket.value;
        return RecoveryGenerationCommand{RecoveryGenerationCommand::Payload{
            issuer_->issue(), step.ticket, step.attempt, step.upper, value_.current_response()}};
    }
};
struct CompactEvidenceOpening {
    ::pal::native_v1::model::HostAuxResult result;
};
// The same immutable prefix is retained by evidence and a sealed marker.
struct CompactPrefixView {
    flux_foundry::lite_ptr<const ::pal::native_v1::ir::Json> value;
};
inline std::string read_compact_prefix(CompactPrefixView prefix) {
    return prefix.value->dump();
}
inline bool select_compact_prefix(CompactPrefixView source, CompactPrefixView successor) {
    auto decimal = [](std::uint32_t cp) { return Py_UNICODE_ISDECIMAL(cp); };
    return ::pal::native_v1::history::compact_preamble::covers_successor(
        &*source.value, &*successor.value, decimal);
}
using CompactMarkerFacts = ::pal::native_v1::model::compact::MarkerFacts;
using CompactMarkerPin = ::pal::native_v1::model::replay::CompactMarkerPin;
using CompactMarkerResult = ::pal::native_v1::model::compact::MarkerResult;
inline CompactMarkerResult seal_compact_marker(CompactPrefixView source,
                                               CompactPrefixView successor,
                                               CompactMarkerFacts facts) {
    namespace m = ::pal::native_v1::model;
    if (!source.value || !successor.value || !source.value->is_array() ||
        !successor.value->is_array())
        return m::host_failure(m::FailureKind::invalid_request, m::Extent::not_submitted,
                               "invalid compact marker facts");
    if (source.value != successor.value && select_compact_prefix(source, successor))
        source = std::move(successor);
    return m::compact::seal_marker(std::move(source.value), std::move(facts));
}
inline CompactMarkerResult
bound_compact_marker(CompactMarkerPin marker, ::pal::native_v1::model::compact::TokenCount count) {
    return ::pal::native_v1::model::compact::bind_marker(std::move(marker), count.value);
}
inline std::string read_compact_marker_fields(CompactMarkerPin marker) {
    return marker.value->fields.dump();
}
inline std::string read_compact_marker_prefix(CompactMarkerPin marker) {
    return marker.value->prefix->dump();
}
inline ::pal::native_v1::model::MountPin
prepare_model_mount(::pal::native_v1::model::MountInput value) {
    return ::pal::native_v1::model::MountPin(std::move(value));
}
inline ::pal::native_v1::model::replay::PolicyPin
prepare_replay_policy(::pal::native_v1::model::replay::Policy value) {
    return ::pal::native_v1::model::replay::PolicyPin(std::move(value));
}
// A projection of an already-joined observation, not a separate poll authority.
struct PresentationPoll {
    ::pal::native_v1::model::ObservedPoll joined;
};
class ModelHost {
    using Lane = ::pal::native_v1::model::ModelHostPort;
    struct Unlock {
        PyThreadState* state = PyEval_SaveThread();
        ~Unlock() {
            PyEval_RestoreThread(state);
        }
    };
    std::unique_ptr<Lane> lane_;

  public:
    explicit ModelHost(unsigned capacity) : lane_(std::make_unique<Lane>(capacity)) {}
    ~ModelHost() {
        Unlock unlock;
        lane_.reset();
    }
    auto status() const noexcept {
        return lane_->status();
    }
    auto apply_usage(::pal::native_v1::model::usage::Command value) noexcept {
        Unlock unlock;
        return lane_->apply_usage(std::move(value));
    }
    auto read_endpoint_catalog(::pal::native_v1::model::endpoints::Query value) noexcept {
        Unlock unlock;
        return lane_->read_endpoint_catalog(value);
    }
    auto read_endpoint_catalog_revision(
        ::pal::native_v1::model::endpoints::RevisionQuery value) noexcept {
        Unlock unlock;
        return lane_->read_endpoint_catalog_revision(std::move(value));
    }
    auto resolve_configured_effort_batch(
        ::pal::native_v1::model::settings::EffortBatchQuery value) noexcept {
        Unlock unlock;
        return lane_->resolve_configured_effort_batch(std::move(value));
    }
    auto resolve_configured_effort(::pal::native_v1::model::settings::EffortQuery value) noexcept {
        Unlock unlock;
        return lane_->resolve_configured_effort(std::move(value));
    }
    auto compile_catalog_policy(::pal::native_v1::model::HostGenerationPolicyQuery value) noexcept {
        Unlock unlock;
        return lane_->compile_catalog_policy(std::move(value));
    }
    auto generation_call(::pal::native_v1::model::GenerationCallCommand value) noexcept {
        Unlock unlock;
        return lane_->generation_call(std::move(value));
    }
    auto
    capture_catalogue_settings(::pal::native_v1::model::HostCatalogueSettingsQuery value) noexcept {
        Unlock unlock;
        return lane_->capture_catalogue_settings(std::move(value));
    }
    auto read_catalogue_output(::pal::native_v1::model::HostCatalogueOutputQuery value) noexcept {
        Unlock unlock;
        return lane_->read_catalogue_output(std::move(value));
    }
    auto read_catalogue_effort(::pal::native_v1::model::HostCatalogueEffortRead value) noexcept {
        Unlock unlock;
        return lane_->read_catalogue_effort(std::move(value));
    }
    auto write_catalogue_effort(::pal::native_v1::model::HostCatalogueEffortCommit value) noexcept {
        Unlock unlock;
        return lane_->write_catalogue_effort(std::move(value));
    }
    auto select_catalogue_route(::pal::native_v1::model::HostCatalogueRouteQuery value) noexcept {
        Unlock unlock;
        return lane_->select_catalogue_route(std::move(value));
    }
    auto read_catalogue_view(::pal::native_v1::model::HostCatalogueViewQuery value) noexcept {
        Unlock unlock;
        return lane_->read_catalogue_view(value);
    }
    auto
    read_catalogue_reminder(::pal::native_v1::model::HostCatalogueReminderQuery value) noexcept {
        Unlock unlock;
        return lane_->read_catalogue_reminder(value);
    }
    auto
    read_catalogue_cache_snapshot(::pal::native_v1::model::HostCatalogueViewQuery value) noexcept {
        Unlock unlock;
        return lane_->read_catalogue_cache_snapshot(value);
    }
    auto read_catalogue_metadata(::pal::native_v1::model::HostCatalogueRouteQuery value) noexcept {
        Unlock unlock;
        return lane_->read_catalogue_metadata(std::move(value));
    }
    auto catalog_replay_policy(::pal::native_v1::model::HostCatalogReplayQuery value) noexcept {
        Unlock unlock;
        return lane_->catalog_replay_policy(std::move(value));
    }
    auto configure_catalog(::pal::native_v1::model::HostCatalogUpdate value) noexcept {
        Unlock unlock;
        return lane_->configure_catalog(std::move(value));
    }
    auto prepare_selection(::pal::native_v1::model::HostSelectionPrepare value) noexcept {
        Unlock unlock;
        return lane_->prepare_selection(std::move(value));
    }
    auto commit_selection(::pal::native_v1::model::HostSelectionCommit value) noexcept {
        Unlock unlock;
        return lane_->commit_selection(std::move(value));
    }
    auto finish_selection(::pal::native_v1::model::HostSelectionFinish value) noexcept {
        Unlock unlock;
        return lane_->finish_selection(std::move(value));
    }
    auto selection_settings(::pal::native_v1::model::settings::SelectionCommand value) noexcept {
        Unlock unlock;
        return lane_->selection_settings(std::move(value));
    }
    auto apply_settings(::pal::native_v1::model::settings::Command value) noexcept {
        Unlock unlock;
        return lane_->apply_settings(std::move(value));
    }
    auto snapshot_settings(::pal::native_v1::model::settings::SnapshotCommand value) noexcept {
        Unlock unlock;
        return lane_->snapshot_settings(std::move(value));
    }
    auto cache_configuration(::pal::native_v1::model::cache_configuration::Command value) noexcept {
        Unlock unlock;
        return lane_->cache_configuration(std::move(value));
    }
    auto typed_binding_policy(::pal::native_v1::model::HostBindingPolicyQuery value) noexcept {
        Unlock unlock;
        return lane_->typed_binding_policy(std::move(value));
    }
    auto binding_policy(::pal::native_v1::model::HostBindingPolicyQuery value) noexcept {
        Unlock unlock;
        return lane_->binding_policy(std::move(value));
    }
    auto cache_lifetime(::pal::native_v1::model::HostCacheLifetimeQuery value) noexcept {
        Unlock unlock;
        return lane_->cache_lifetime(std::move(value));
    }
    auto cache_anchor(::pal::native_v1::model::anchor::Query value) noexcept {
        Unlock unlock;
        return lane_->cache_anchor(std::move(value));
    }
    auto cache_reminder(::pal::native_v1::model::reminder::Command value) noexcept {
        Unlock unlock;
        return lane_->cache_reminder(std::move(value));
    }
    auto keepalive_account(::pal::native_v1::model::keepalive::Command value) noexcept {
        Unlock unlock;
        return lane_->keepalive_account(std::move(value));
    }
    auto begin_delay(::pal::native_v1::model::DelayMilliseconds value) noexcept {
        Unlock unlock;
        return lane_->begin_delay(value);
    }
    auto take_delay(::pal::native_v1::model::HostNumber id) noexcept {
        Unlock unlock;
        return lane_->take_delay(id);
    }
    auto cancel_delay(::pal::native_v1::model::HostNumber id) noexcept {
        Unlock unlock;
        return lane_->cancel_delay(id);
    }
    auto configure_secrets(::pal::native_v1::security::SecretStoreSetup value) noexcept {
        Unlock unlock;
        return lane_->configure_secrets(std::move(value));
    }
    auto mount(::pal::native_v1::model::MountRequest value) noexcept {
        Unlock unlock;
        return lane_->mount_config(std::move(value));
    }
    auto retire(std::string endpoint) noexcept {
        Unlock unlock;
        return lane_->retire(std::move(endpoint));
    }
    auto retain(::pal::native_v1::model::EndpointIds value) noexcept {
        Unlock unlock;
        return lane_->retain(std::move(value));
    }
    auto shutdown() noexcept {
        Unlock unlock;
        return lane_->shutdown();
    }
    auto prepare_left(::pal::native_v1::model::LeftUpdate value) noexcept {
        Unlock unlock;
        return lane_->prepare_left(std::move(value));
    }
    auto synchronize_left(::pal::native_v1::model::LeftSync value) noexcept {
        Unlock unlock;
        return lane_->synchronize_left(std::move(value));
    }
    auto measure_budget(::pal::native_v1::model::budget::Input value) noexcept {
        Unlock unlock;
        return lane_->measure_budget(std::move(value));
    }
    auto measure_switch_advice(::pal::native_v1::model::budget::SwitchAssessment value) noexcept {
        Unlock unlock;
        return lane_->measure_switch_advice(std::move(value));
    }
    ::pal::native_v1::model::budget::Planned
    plan_budget(::pal::native_v1::model::budget::PlanningInput value) noexcept {
        Unlock unlock;
        return lane_->plan_budget(std::move(value));
    }
    auto plan_count_request(::pal::native_v1::model::budget::PlanningInput value) noexcept {
        Unlock unlock;
        return lane_->plan_count_request(std::move(value));
    }
    auto begin_compact(::pal::native_v1::model::CompactStart value) noexcept {
        Unlock unlock;
        return lane_->begin_compact(std::move(value));
    }
    auto advance_compact_program(::pal::native_v1::model::CompactProgramAdvance input) noexcept {
        Unlock unlock;
        return lane_->advance_compact_program(std::move(input));
    }
    CompactEvidenceOpening
    describe_owned_compact_pair(::pal::native_v1::model::OwnedCompactPair value) noexcept {
        Unlock unlock;
        return {lane_->describe_owned_compact_pair(std::move(value))};
    }
    CompactEvidenceOpening
    open_owned_compact(::pal::native_v1::model::OwnedCompactOpening value) noexcept {
        Unlock unlock;
        return {lane_->open_owned_compact(std::move(value))};
    }
    auto
    open_catalogue_successor(::pal::native_v1::model::CatalogueSuccessorOpening value) noexcept {
        Unlock unlock;
        return lane_->open_catalogue_successor(std::move(value));
    }
    auto open_owned_successor(::pal::native_v1::model::OwnedSuccessorOpening value) noexcept {
        Unlock unlock;
        return lane_->open_owned_successor(std::move(value));
    }
    auto open_compact_count(::pal::native_v1::model::CompactCountOpening value) noexcept {
        Unlock unlock;
        return lane_->open_compact_count(std::move(value));
    }
    auto control_compact(::pal::native_v1::model::compact::Control value) noexcept {
        Unlock unlock;
        return lane_->control_compact(value);
    }
    auto finalize_catalogue_compact(::pal::native_v1::model::HostNumber input) noexcept {
        Unlock unlock;
        return lane_->finalize_catalogue_compact(input);
    }
    auto complete_compact_replay(::pal::native_v1::model::compact::CompleteReplay value) noexcept {
        Unlock unlock;
        return lane_->complete_compact_replay(value);
    }
    auto finish_compact(::pal::native_v1::model::compact::Finish value) noexcept {
        Unlock unlock;
        return lane_->finish_compact(value);
    }
    auto open_source_price(::pal::native_v1::model::GenerateOpening value) noexcept {
        Unlock unlock;
        return lane_->open_source_price(std::move(value));
    }
    auto open_retained_count(::pal::native_v1::model::RetainedCount value) noexcept {
        Unlock unlock;
        return lane_->open_retained_count(std::move(value));
    }
    auto remember_budget(::pal::native_v1::model::budget::Remember value) noexcept {
        Unlock unlock;
        return lane_->remember_budget(std::move(value));
    }
    auto plan_generation_budget(::pal::native_v1::model::budget::PlanningInput value) noexcept {
        Unlock unlock;
        return lane_->plan_generation_budget(std::move(value));
    }
    auto remember_usage(::pal::native_v1::model::budget::RememberUsage value) noexcept {
        Unlock unlock;
        return lane_->remember_usage(std::move(value));
    }
    auto
    prepare_compact_generation(::pal::native_v1::model::PrepareCompactGeneration value) noexcept {
        Unlock unlock;
        return lane_->prepare_compact_generation(std::move(value));
    }
    auto assess_catalogue_switch(::pal::native_v1::model::HostCatalogueSwitchQuery value) noexcept {
        Unlock unlock;
        return lane_->assess_catalogue_switch(std::move(value));
    }
    auto
    prepare_catalogue_request(::pal::native_v1::model::HostCataloguePreparation value) noexcept {
        Unlock unlock;
        return lane_->prepare_catalogue_request(std::move(value));
    }
    auto prepare_generation(::pal::native_v1::model::budget::PrepareGeneration value) noexcept {
        Unlock unlock;
        return lane_->prepare_generation(std::move(value));
    }
    auto generate_retained(::pal::native_v1::model::RetainedGenerate value) noexcept {
        Unlock unlock;
        return lane_->generate_retained(std::move(value));
    }
    auto forget_left(::pal::native_v1::model::LeftAccess value) noexcept {
        Unlock unlock;
        return lane_->forget_left(std::move(value));
    }
    auto recover_transform(::pal::native_v1::model::HostRecoveryTransform value) noexcept {
        Unlock unlock;
        return lane_->recover_transform(std::move(value));
    }
    auto
    finish_catalogue_generation(::pal::native_v1::model::HostRecoveryProgramStart value) noexcept {
        Unlock unlock;
        return lane_->finish_catalogue_generation(std::move(value));
    }
    auto start_recovery_program(::pal::native_v1::model::HostRecoveryProgramStart value) noexcept {
        Unlock unlock;
        return lane_->start_recovery_program(std::move(value));
    }
    auto
    advance_recovery_program(::pal::native_v1::model::HostRecoveryProgramAdvance value) noexcept {
        Unlock unlock;
        return lane_->advance_recovery_program(std::move(value));
    }
    auto abort_recovery_program(::pal::native_v1::model::HostNumber value) noexcept {
        Unlock unlock;
        return lane_->abort_recovery_program(value);
    }
    auto prepare_recovery_budget(::pal::native_v1::model::HostRecoveryBudgetProbe value) noexcept {
        Unlock unlock;
        return lane_->prepare_recovery_budget(std::move(value));
    }
    auto finish_recovery_budget(::pal::native_v1::model::HostRecoveryBudgetFinish value) noexcept {
        Unlock unlock;
        return lane_->finish_recovery_budget(std::move(value));
    }
    auto generate_recovery(::pal::native_v1::model::HostRecoveryGenerate value) noexcept {
        Unlock unlock;
        return lane_->generate_recovery(std::move(value));
    }
    auto generate(::pal::native_v1::model::HostGenerate value) noexcept {
        Unlock unlock;
        return lane_->generate(std::move(value));
    }
    CompactEvidenceOpening
    describe_retained_input(::pal::native_v1::model::GenerateOpening opening) noexcept {
        using namespace ::pal::native_v1::model;
        Unlock unlock;
        return {lane_->prepare_retained_aux(
            {std::move(opening), AuxKind::describe_compact, CountMode::generation, 0})};
    }
    auto prepare_retained_aux(::pal::native_v1::model::RetainedAux value) noexcept {
        Unlock unlock;
        return lane_->prepare_retained_aux(std::move(value));
    }
    auto prepare_aux(::pal::native_v1::model::HostAux value) noexcept {
        Unlock unlock;
        return lane_->prepare_aux(std::move(value));
    }
    auto prepare_budget_count(::pal::native_v1::model::HostBudgetCount value) noexcept {
        Unlock unlock;
        return lane_->prepare_budget_count(std::move(value));
    }
    auto begin_poll(::pal::native_v1::model::HostNumber number) noexcept {
        Unlock unlock;
        return lane_->begin_poll(number);
    }
    auto begin_presentation_poll(::pal::native_v1::model::HostNumber number) noexcept {
        Unlock unlock;
        return lane_->begin_presentation_poll(number);
    }
    auto take_poll(::pal::native_v1::model::PollKey value) noexcept {
        Unlock unlock;
        return lane_->take_observed_poll(value);
    }
    PresentationPoll take_presentation_poll(::pal::native_v1::model::PollKey value) noexcept {
        Unlock unlock;
        return {lane_->take_observed_poll(value)};
    }
    auto close_poll(::pal::native_v1::model::HostNumber number) noexcept {
        Unlock unlock;
        return lane_->close_poll(number);
    }
    auto next(::pal::native_v1::model::HostNumber value) noexcept {
        Unlock unlock;
        return lane_->next_observed(value);
    }
    auto cancel(::pal::native_v1::model::HostNumber value) noexcept {
        Unlock unlock;
        return lane_->cancel(value);
    }
    auto close_stream(::pal::native_v1::model::HostNumber value) noexcept {
        Unlock unlock;
        return lane_->close(value);
    }
    auto accept_stream(::pal::native_v1::model::HostNumber value) noexcept {
        Unlock unlock;
        return lane_->accept_stream(value);
    }
    auto prepare_keepalive(::pal::native_v1::model::HostKeepaliveOpen value) noexcept {
        Unlock unlock;
        return lane_->prepare_keepalive(std::move(value));
    }
    auto drop_keepalive(::pal::native_v1::model::HostDropKeepalive value) noexcept {
        Unlock unlock;
        return lane_->drop_keepalive(std::move(value));
    }
    auto user_selected(::pal::native_v1::model::HostAccessSelection value) noexcept {
        Unlock unlock;
        return lane_->user_selected(std::move(value));
    }
    auto activate_endpoint(std::string value) noexcept {
        Unlock unlock;
        return lane_->activate_endpoint(std::move(value));
    }
    auto retire_cache_turn(::pal::native_v1::model::RetireCacheTurn value) noexcept {
        Unlock unlock;
        return lane_->retire_cache_turn(std::move(value));
    }
    auto count(::pal::native_v1::model::HostRequest value) noexcept {
        Unlock unlock;
        return lane_->count(std::move(value));
    }
    auto compact(::pal::native_v1::model::HostCompact value) noexcept {
        Unlock unlock;
        return lane_->compact(std::move(value));
    }
};
}
