#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "compact_admission.hpp"
#include "budget_book.hpp"
#include "compact_replay.hpp"
#include "replay_guard.hpp"
#include <cstdio>
#include <map>

namespace pal::native_v1::model::compact {
class Attempts {
    struct Entry {
        std::string endpoint;
        std::optional<replay::CatalogBinding> catalogue;
        ir::RequestRef::Identity source;
        ir::FrozenInput opaque_prefix, opaque_successor;
        Admission admission;
        std::optional<CountTerms> active;
        std::uint64_t physical =
            0; // exact HostStream carrier, cleared only at physical join/refusal
        bool submitting = false;
        bool has_pending;
        bool source_described = false;
        std::optional<ir::RequestRef::Identity> pending;
        std::optional<MarkerRoute> route;
        std::optional<std::string> base;
        std::optional<CompactionEvidence> evidence;
        struct SuccessorSeed {
            replay::CompactMarkerPin marker;
            ir::RequestRef base;
        };
        std::optional<SuccessorSeed> successor;
        std::optional<replay::CompactOutputPin> output;
        bool has_marker() const noexcept {
            return successor && successor->marker.value;
        }
        bool has_output() const noexcept {
            return output && output->value;
        }
        std::optional<ir::Json> usage;

        std::optional<Tokens> successor_count;
        std::optional<std::pair<budget::RetainedBudgetContext, budget::Limits>> successor_context;
        void retain_context(budget::GenerateSeed const* seed) {
            if (seed->recovery && seed->recovery->facts && seed->recovery->facts->context)
                successor_context.emplace(*seed->recovery->facts->context, seed->recovery->limits);
            else
                successor_context.reset();
        }
        explicit Entry(CompactStart input)
            : endpoint(std::exchange(input.seed.endpoint, {})),
              catalogue(std::exchange(input.seed.catalog, {})), source(input.seed.right.identity()),
              opaque_prefix(input.seed.opaque_prefix),
              opaque_successor(input.seed.opaque_successor),
              admission({input.seed.compact_facts.window}, {input.seed.compact_facts.maximum},
                        {input.seed.compact_facts.standard}, input.pending, input.tail),
              has_pending(input.pending), route(std::exchange(input.replay, {})),
              base(route ? marker_base(input.seed.right->policy.thinking_level) : std::nullopt) {
            retain_context(&input.seed);
        }
    };
    std::map<std::uint64_t, Entry> entries_;
    std::uint64_t next_ = 1;
    std::size_t capacity_;

    static bool same_catalogue(std::optional<replay::CatalogBinding> const* a,
                               std::optional<replay::CatalogBinding> const* b) noexcept {
        return (!*a && !*b) ||
               (*a && *b && (*a)->owner == (*b)->owner && (*a)->generation == (*b)->generation &&
                (*a)->endpoint == (*b)->endpoint && (*a)->digest == (*b)->digest);
    }
    static Failure stale(Extent extent) {
        return host_failure(FailureKind::invalid_request, extent,
                            "stale or out-of-order compact count");
    }
    static Failure stale() {
        return stale(Extent::not_submitted);
    }

  public:
    explicit Attempts(std::size_t capacity) : capacity_(capacity) {}
    CompactStarted begin(CompactStart input) {
        if (!input.seed.right || input.seed.endpoint.empty() ||
            bool(input.seed.opaque_prefix) != bool(input.seed.opaque_successor) ||
            (input.seed.opaque_successor &&
             (input.pending || input.tail ||
              !replay::ordinary_successor_layout(input.seed.opaque_successor))))
            return stale();
        if (input.replay &&
            (input.replay->model.empty() || input.replay->origin.empty() ||
             input.replay->adapter.empty() || !input.replay->decimals ||
             !input.seed.right->model_hint || *input.seed.right->model_hint != input.replay->model))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "compact replay route does not match measured source");
        if (!next_ || entries_.size() >= capacity_)
            return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                "native compact attempt capacity");
        auto number = next_++;
        entries_.try_emplace(number, transfer::move(input));
        return AttemptId{number};
    }

    [[nodiscard]] bool matches_native_source(AttemptId id,
                                             budget::GenerateSeed const* seed) const noexcept {
        auto found = entries_.find(id.value);
        return found != entries_.end() && seed->opaque_prefix &&
               seed->opaque_prefix == found->second.opaque_prefix &&
               seed->opaque_successor == found->second.opaque_successor && seed->right &&
               found->second.source.matches(seed->right) &&
               seed->endpoint == found->second.endpoint &&
               same_catalogue(&seed->catalog, &found->second.catalogue);
    }

    [[nodiscard]] bool native_owned(AttemptId id) const noexcept {
        auto found = entries_.find(id.value);
        return found != entries_.end() && bool(found->second.opaque_prefix);
    }

    ProgramEffect program_effect(AttemptId id) const noexcept {
        auto found = entries_.find(id.value);
        if (found == entries_.end() || !found->second.catalogue || !found->second.route ||
            found->second.active || found->second.submitting || found->second.physical)
            return ProgramEffect::invalid;
        return found->second.admission.program_effect();
    }
    bool open_physical(AttemptId id, std::uint64_t number) noexcept {
        auto found = entries_.find(id.value);
        if (found == entries_.end() || !number || found->second.physical ||
            (!found->second.active && !found->second.submitting))
            return false;
        found->second.physical = number;
        return true;
    }
    bool join_physical(AttemptId id, std::uint64_t number) noexcept {
        auto found = entries_.find(id.value);
        if (found == entries_.end() || !number || found->second.physical != number)
            return false;
        found->second.physical = 0;
        return true;
    }
    using Preparation = std::variant<CountTerms, CountReceipt, Failure>;
    Preparation prepare(AttemptId id, CountStage stage, budget::GenerateSeed const* seed) {
        auto found = entries_.find(id.value);
        if (found == entries_.end())
            return stale();
        auto* entry = &found->second;
        if (!seed->right || seed->endpoint != entry->endpoint ||
            !same_catalogue(&entry->catalogue, &seed->catalog) || entry->active ||
            entry->submitting || entry->physical || !entry->admission.awaits(stage))
            return stale();
        if (entry->route &&
            (!seed->right->model_hint || *seed->right->model_hint != entry->route->model))
            return stale();
        if (stage == CountStage::source && (!entry->source.matches(seed->right) ||
                                            (entry->opaque_prefix != seed->opaque_prefix ||
                                             entry->opaque_successor != seed->opaque_successor)))
            return stale();
        if (stage == CountStage::pending) {
            entry->pending.emplace(seed->right.identity());
            entry->retain_context(seed);
            auto step = entry->admission.pending({seed->compact_facts.estimate},
                                                 {seed->compact_facts.target});
            if (step.action != Action::count_pending)
                return CountReceipt{step};
        }
        CountTerms terms{id, stage, seed->compact_facts.target};
        entry->active.emplace(terms);
        return terms;
    }

    std::variant<CountReceipt, Failure> settle(CountTerms terms, Tokens count,
                                               Extent extent) noexcept {
        auto found = entries_.find(terms.attempt.value);
        if (found == entries_.end())
            return stale(extent);
        auto* entry = &found->second;
        if (!entry->active || entry->active->stage != terms.stage ||
            entry->active->target != terms.target)
            return stale(extent);
        entry->active.reset();
        switch (terms.stage) {
        case CountStage::source:
            if (entry->opaque_prefix)
                return CountReceipt{entry->admission.resident_source({count}, {terms.target}),
                                    count};
            return CountReceipt{entry->admission.source({count}, {terms.target}), count};
        case CountStage::pending:
            return CountReceipt{entry->admission.pending_count({count}), count};
        case CountStage::successor: {
            auto step = entry->admission.successor_count({count}, {terms.target});
            if (entry->route && step.action == Action::check_binding)
                entry->successor_count.emplace(count);
            return CountReceipt{step, count};
        }
        }
        return stale(extent);
    }
    struct Description {
        Step step;
        bool retained = false;
    };
    Description authorize(AttemptId id, OwnedOp operation, budget::GenerateSeed const* seed,
                          ir::RequestRef projection, CompactionEvidence* evidence) noexcept {
        const Step refused{Action::refused, 0,
                           "Compact admission received an out-of-order receipt"};
        auto found = entries_.find(id.value);
        if (found == entries_.end())
            return {refused};
        auto* entry = &found->second;
        if (entry->active || entry->submitting || entry->physical ||
            seed->endpoint != entry->endpoint ||
            !same_catalogue(&entry->catalogue, &seed->catalog) || !entry->admission.describing())
            return {refused};
        bool source = operation == OwnedOp::describe_source;
        if (source) {
            if (entry->source_described || !entry->source.matches(seed->right) ||
                (entry->opaque_prefix != seed->opaque_prefix ||
                 entry->opaque_successor != seed->opaque_successor))
                return {refused};
            entry->source_described = true;
            if (entry->has_pending) {
                if (entry->route)
                    entry->evidence.emplace(std::exchange(*evidence, {}));
                return {{Action::describe}, bool(entry->route)};
            }
        } else if (operation != OwnedOp::describe_pending || !entry->has_pending ||
                   !entry->source_described || !entry->pending ||
                   !entry->pending->matches(seed->right))
            return {refused};
        if (entry->route) {
            if (!source && !entry->evidence)
                return {refused};
            auto marker = source ? seal_evidence(std::exchange(*evidence, {}), {}, *entry->route,
                                                 entry->endpoint, entry->base)
                                 : seal_evidence(*std::exchange(entry->evidence, std::nullopt),
                                                 std::exchange(*evidence, {}), *entry->route,
                                                 entry->endpoint, entry->base);
            entry->evidence.reset();
            if (std::holds_alternative<replay::CompactMarkerPin>(marker)) {
                entry->successor.emplace(std::get<replay::CompactMarkerPin>(transfer::move(marker)),
                                         entry->has_pending ? transfer::move(projection)
                                                            : seed->right);
            } else
                return {{Action::refused, 0, "invalid native compact replay evidence"}, true};
        }
        return {entry->admission.described(), bool(entry->route)};
    }
    Step reserve_submission(AttemptId id, budget::GenerateSeed const* seed) noexcept {
        auto found = entries_.find(id.value);
        if (found == entries_.end())
            return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
        auto* entry = &found->second;
        if (entry->active || entry->submitting || entry->physical || !entry->source_described ||
            seed->endpoint != entry->endpoint ||
            !same_catalogue(&entry->catalogue, &seed->catalog) ||
            !entry->source.matches(seed->right) ||
            (entry->opaque_prefix != seed->opaque_prefix ||
             entry->opaque_successor != seed->opaque_successor))
            return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
        if (entry->route && !entry->has_marker())
            return {Action::refused, 0, "native compact marker unavailable"};
        auto step = entry->admission.submission_target();
        if (step.action == Action::submit)
            entry->submitting = true;
        return step;
    }
    struct Submission {
        Step step;
        replay::CompactMarkerPin marker{};
        replay::CompactOutputPin output{};
    };
    Submission settle_submission(AttemptId id, CompactionProposal* proposal) noexcept {
        auto found = entries_.find(id.value);
        if (found == entries_.end() || !found->second.submitting)
            return {{Action::refused, 0, "Compact admission received an out-of-order receipt"}};
        auto* entry = &found->second;
        entry->submitting = false;
        if (entry->route) {
            if (!entry->has_marker() ||
                !replay::window_output(&proposal->output, entry->successor->marker.value->shape)) {
                std::fputs(
                    entry->has_marker()
                        ? "pal-diag {\"event\":\"compact_proposal_refused\",\"reason\":\"window\"}\n"
                        : "pal-diag {\"event\":\"compact_proposal_refused\",\"reason\":\"marker\"}\n",
                    stderr);
                return {{Action::refused, 0, "invalid native compact proposal"}};
            }
            entry->output.emplace(replay::CompactOutputPin{
                flux_foundry::make_lite_ptr<const ir::Json>(std::exchange(proposal->output, {}))});
            if (entry->catalogue)
                entry->usage.emplace(proposal->usage);
        }
        auto step = entry->admission.submitted();
        if (step.action != Action::verify_successor || !entry->route)
            return {step};
        return {step, entry->successor->marker, *entry->output};
    }
    bool verifies_successor(AttemptId id, ir::RequestRef const* request) const {
        auto found = entries_.find(id.value);
        if (found == entries_.end())
            return false;
        auto const* entry = &found->second;
        return !entry->route ||
               (entry->admission.awaits(CountStage::successor) && entry->has_marker() &&
                entry->has_output() &&
                matches_successor(request, &entry->successor->marker, &*entry->output));
    }
    class SuccessorCandidate {
        friend class Attempts;
        AttemptId attempt_;
        ir::RequestRef request_;
        SuccessorCandidate(AttemptId attempt, ir::RequestRef request) noexcept
            : attempt_(attempt), request_(transfer::move(request)) {}

      public:
        SuccessorCandidate(SuccessorCandidate&&) noexcept = default;
        SuccessorCandidate(SuccessorCandidate const&) = delete;
        ir::RequestRef request() const noexcept {
            return request_;
        }
    };
    std::variant<SuccessorCandidate, Failure> successor(AttemptId id, std::string_view endpoint,
                                                        std::string_view model) const {
        auto found = entries_.find(id.value);
        if (found == entries_.end())
            return stale();
        auto const* entry = &found->second;
        if (!entry->route || entry->endpoint != endpoint || entry->route->model != model ||
            entry->active || entry->submitting || entry->physical ||
            !entry->admission.awaits(CountStage::successor) || !entry->has_marker() ||
            !entry->has_output() || !entry->successor->base)
            return stale();
        auto identity = compact_seed_identity();
        if (std::holds_alternative<Failure>(identity))
            return std::get<Failure>(transfer::move(identity));
        auto built = build_successor(
            entry->successor->base, entry->has_pending, entry->successor->marker, *entry->output,
            std::get<std::string>(transfer::move(identity)), entry->opaque_successor);
        if (auto* error = std::get_if<ir::Error>(&built)) {
            auto failure = host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                        std::string(error->diagnostic));
            failure.ir_error.emplace(error->kind);
            return failure;
        }
        return SuccessorCandidate(id, std::get<ir::RequestRef>(transfer::move(built)));
    }
    std::variant<CountTerms, Failure> reserve_successor(SuccessorCandidate candidate,
                                                        Tokens target) {
        auto found = entries_.find(candidate.attempt_.value);
        if (found == entries_.end())
            return stale();
        auto* entry = &found->second;
        if (!entry->route || entry->active || entry->submitting || entry->physical ||
            !entry->admission.awaits(CountStage::successor) || !entry->has_marker() ||
            !entry->has_output() || !entry->successor->base)
            return stale();
        if (!candidate.request_)
            return stale();
        CountTerms terms{candidate.attempt_, CountStage::successor, target};
        entry->active.emplace(terms);
        return terms;
    }
    std::optional<std::pair<budget::RetainedBudgetContext, budget::Limits>>
    successor_context(AttemptId id) const {
        auto found = entries_.find(id.value);
        if (found == entries_.end() || !found->second.catalogue ||
            !found->second.admission.awaits(CountStage::successor))
            return {};
        return found->second.successor_context;
    }
    std::optional<replay::CatalogBinding> catalogue(AttemptId id) const {
        auto found = entries_.find(id.value);
        return found == entries_.end() ? std::nullopt : found->second.catalogue;
    }
    bool catalogue_matches(AttemptId id,
                           std::optional<replay::CatalogBinding> value) const noexcept {
        auto found = entries_.find(id.value);
        return found != entries_.end() && same_catalogue(&found->second.catalogue, &value);
    }
    CatalogueCompleted complete_catalogue(AttemptId id, bool current) noexcept {
        auto found = entries_.find(id.value);
        if (found == entries_.end() || found->second.active || found->second.submitting ||
            found->second.physical)
            return Step{Action::refused, 0, "Compact admission received an out-of-order receipt"};
        auto* entry = &found->second;
        if (!entry->catalogue || !entry->route || !entry->has_marker() || !entry->has_output() ||
            !entry->successor_count || !entry->usage)
            return Step{Action::refused, 0, "Compact admission received an out-of-order receipt"};
        if (!current)
            return entry->admission.binding(false);
        auto bound = bind_marker(entry->successor->marker, *entry->successor_count);
        if (std::holds_alternative<Failure>(bound))
            return std::get<Failure>(transfer::move(bound));
        auto step = entry->admission.binding(true);
        if (step.action != Action::complete)
            return step;
        CatalogueResult result{*std::exchange(entry->output, std::nullopt),
                               std::get<replay::CompactMarkerPin>(transfer::move(bound)),
                               *entry->successor_count,
                               std::exchange(entry->endpoint, {}),
                               std::exchange(entry->route->model, {}),
                               std::exchange(*entry->usage, {})};
        entries_.erase(found);
        return result;
    }
    ReplayCompleted complete_replay(CompleteReplay input) noexcept {
        auto found = entries_.find(input.attempt.value);
        if (found == entries_.end() || found->second.active || found->second.submitting ||
            found->second.physical)
            return Step{Action::refused, 0, "Compact admission received an out-of-order receipt"};
        auto* entry = &found->second;
        if (!entry->route || !entry->has_marker() || !entry->has_output() ||
            !entry->successor_count)
            return Step{Action::refused, 0, "Compact admission received an out-of-order receipt"};
        if (!input.same_adapter.value_or(false))
            return entry->admission.binding(false);
        auto bound = bind_marker(entry->successor->marker, *entry->successor_count);
        if (std::holds_alternative<Failure>(bound))
            return std::get<Failure>(transfer::move(bound));
        auto step = entry->admission.binding(true);
        if (step.action != Action::complete)
            return step;
        auto marker = std::get<replay::CompactMarkerPin>(transfer::move(bound));
        entries_.erase(found);
        return marker;
    }
    Step control(Control input) noexcept {
        auto found = entries_.find(input.attempt.value);
        if (found == entries_.end() ||
            (found->second.active || found->second.submitting || found->second.physical))
            return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
        auto* admission = &found->second.admission;
        switch (input.action) {
        case ControlAction::described:
        case ControlAction::submitted:
        case ControlAction::check_binding:
            return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
        case ControlAction::complete_binding: {
            if (found->second.route)
                return {Action::refused, 0, "native compact replay requires owned completion"};
            auto step = admission->binding(input.same_adapter);
            if (step.action == Action::complete)
                entries_.erase(found);
            return step;
        }
        }
        return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
    }
    FailureDisposition finish(Finish input) noexcept {
        auto found = entries_.find(input.attempt.value);
        if (found == entries_.end() || found->second.physical)
            return FailureDisposition::invalid;
        auto result = found->second.admission.failed(input.possibly_submitted);
        entries_.erase(found);
        return result;
    }
    void clear() noexcept {
        entries_.clear();
    }
};
}
