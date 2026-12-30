#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "../history/turn_table.hpp"
#include "continuity_projection.hpp"
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::prompt {
// One detached projection for preparation and the subsequent retained
// opening. The model owner remains responsible for all policy, admission,
// provider binding and budget decisions. This value grants no effect or
// execution authority. It contains only the already published model view.
struct ModelProjectionInput {
    std::string source, turn;
    history::TableNumber active;
    history::ProjectionScope scope = history::ProjectionScope::ordinary;
    std::string dynamic_id{};
};
struct ModelPreparationInput {
    ModelProjectionInput history;
    model::HostGenerationPolicyQuery policy;
    model::budget::Surface surface;
    model::budget::Limits limits;
    ir::ToolBatch frozen_tools{};
};
class ModelProjection {
    ModelProjectionInput selection_;
    history::TableModelProjection projection_;
    history::OwnerStamp cut_;
    model::HostCataloguePreparation preparation_;

    ModelProjection(ModelProjectionInput selection, history::TableModelProjection projection,
                    history::OwnerStamp cut, model::HostCataloguePreparation preparation)
        : selection_(transfer::move(selection)), projection_(transfer::move(projection)),
          cut_(transfer::move(cut)), preparation_(transfer::move(preparation)) {}

  public:
    using Result = std::variant<ModelProjection, history::TableOutcome>;
    // Synchronous owner-local capture; only sealed semantic pins survive.
    [[nodiscard]] static Result capture(history::TurnTable* table, history::CutAuthority const* cut,
                                        ModelPreparationInput input) {
        auto const* selection = &input.history;
        auto observed = cut->read();
        if (observed.status != history::Status::ok || !observed.stamp)
            return history::TableOutcome{history::TableCode::stale,
                                         "model continuity cut unavailable"};
        auto stamp = *transfer::move(observed).stamp;
        if (stamp.whole > std::numeric_limits<std::size_t>::max() ||
            stamp.intra > std::numeric_limits<std::size_t>::max())
            return history::TableOutcome{history::TableCode::invalid,
                                         "model continuity cut outside native range"};
        history::SubmissionPosition position{static_cast<std::size_t>(stamp.whole),
                                             static_cast<std::size_t>(stamp.intra)};
        auto state = std::optional{table->model_continuity_state(position)};
        if (!state->outcome)
            return state->outcome;
        auto projected = std::optional{table->model_projection(selection->source, selection->turn,
                                                               selection->active, selection->scope,
                                                               selection->dynamic_id)};
        if (!projected->outcome)
            return projected->outcome;
        if (!state->identity.source_id.empty() && !state->standalone && state->anchor.empty()) {
            // Legacy text summaries bind once against the exact visible durable
            // identities. The existing native metadata transaction owns the
            // publication; a changed closed token requires a fresh data capture.
            std::vector<std::string> visible;
            for (std::size_t i = 0; i < projected->stable.size(); ++i)
                for (auto msg = projected->stable[i].get()->cbegin();
                     msg != projected->stable[i].get()->cend(); ++msg)
                    visible.push_back(msg->message_id);
            for (auto slice : projected->right->slices())
                for (auto message : slice.messages())
                    visible.emplace_back(message.message_id);
            auto bound = table->prepare_continuity_anchor({true,
                                                           state->identity.turn_id,
                                                           state->identity.source_id,
                                                           {state->identity.token},
                                                           transfer::move(visible),
                                                           false});
            if (!bound.mutation.outcome)
                return bound.mutation.outcome;
            if (bound.anchor.empty()) {
                if (bound.mutation.ticket.value) {
                    auto aborted = table->abort(bound.mutation.ticket);
                    if (!aborted)
                        return aborted;
                }
                return history::TableOutcome{history::TableCode::schema,
                                             "missing model continuity anchor receipt"};
            }
            if (bound.mutation.ticket.value) {
                auto published = table->publish(bound.mutation.ticket);
                if (!published) {
                    auto aborted = table->abort(bound.mutation.ticket);
                    return aborted ? published : aborted;
                }
                projected.emplace(table->model_projection(selection->source, selection->turn,
                                                          selection->active, selection->scope,
                                                          selection->dynamic_id));
                if (!projected->outcome)
                    return projected->outcome;
            }
            state.emplace(table->model_continuity_state(position));
            if (!state->outcome)
                return state->outcome;
            if (state->identity.token != bound.mutation.token.value ||
                state->anchor != bound.anchor || state->standalone)
                return history::TableOutcome{history::TableCode::stale,
                                             "continuity anchor publication changed"};
        }
        auto continuity = project_continuity(table);
        if (!continuity.wire.outcome)
            return continuity.wire.outcome;
        if (continuity.wire.messages) {
            projected.emplace(state->standalone
                                  ? table->place_model_standalone_seed(
                                        *std::exchange(projected, std::nullopt), selection->scope,
                                        std::exchange(continuity.wire.messages, {}))
                                  : table->place_model_anchored_seed(
                                        *std::exchange(projected, std::nullopt), selection->scope,
                                        selection->turn, std::exchange(state->anchor, {}),
                                        std::exchange(continuity.wire.messages, {})));
            if (!projected->outcome)
                return projected->outcome;
        }
        auto const* policy = &input.policy;
        model::budget::Input budget{
            .key = {policy->endpoint, input.surface.logical_scope_id},
            .boundary = model::budget::BoundaryProfile{policy->generation, policy->digest},
            .preamble = "[]",
            .stable = projected->stable,
            .right = "",
            .frozen_tools = std::exchange(input.frozen_tools, {}),
            .surface = std::exchange(input.surface, {}),
            .active_input = projected->right};
        model::HostCataloguePreparation preparation{std::exchange(input.policy, {}),
                                                    {transfer::move(budget), input.limits},
                                                    false,
                                                    true,
                                                    true,
                                                    true};
        return ModelProjection(transfer::move(input).history, *transfer::move(projected),
                               transfer::move(stamp), transfer::move(preparation));
    }
    // A prepared budget is not permission to use changed history. Recheck
    // the exact owner observation before binding the retained opening.
    [[nodiscard]] history::TableOutcome current(history::TurnTable* table,
                                                history::CutAuthority const* cut) const {
        auto observed = cut->read();
        if (observed.status != history::Status::ok || !observed.stamp || *observed.stamp != cut_)
            return {history::TableCode::stale, "model continuity cut changed"};
        return table->validate_model_projection(projection_.table, projection_.selection,
                                                selection_.source, selection_.turn,
                                                projection_.active, selection_.scope);
    }
    [[nodiscard]] bool reused_settled() const noexcept {
        return projection_.reused_settled;
    }
    [[nodiscard]] model::HostCataloguePreparation preparation() const {
        return preparation_;
    }
    // A local budget is ready for the ordinary generation path only.
    // Return the original model receipt unchanged for count/compact/refusal
    // so the enclosing owner cannot mistake it for an admitted opening.
    using BoundBinding = std::variant<model::BoundGenerateOpening, history::TableOutcome,
                                      model::HostCataloguePrepared, model::Failure>;
    [[nodiscard]] static BoundBinding bind_receipt(model::HostGenerationPolicyQuery policy,
                                                   ir::ActiveInput active,
                                                   model::CountProjection layout,
                                                   model::HostCataloguePrepared receipt,
                                                   std::uint32_t timeout, bool poll) {
        if (receipt.admission.code != model::HostCatalogCode::ok || !receipt.admission.storage ||
            receipt.admission.result.decision.code != model::policy::Code::ok || receipt.failure ||
            !receipt.prepared || !receipt.prepared->input)
            return receipt;
        auto const* plan = &receipt.prepared->budget.count.plan;
        if (!plan->measured || plan->policy.count != model::budget::CountAction::local ||
            (plan->policy.admission && plan->policy.admission->compact_required))
            return receipt;
        auto seed = *transfer::move(receipt).prepared->input;
        if (!seed.right || !seed.catalog || seed.catalog->generation != policy.generation ||
            seed.catalog->digest != policy.digest || seed.catalog->endpoint != policy.endpoint ||
            seed.endpoint != policy.endpoint || seed.active_input != active || !timeout)
            return model::host_failure(model::FailureKind::invalid_request,
                                       model::Extent::not_submitted,
                                       "retained prompt receipt binding changed");
        return model::BoundGenerateOpening{transfer::move(seed), transfer::move(layout), timeout,
                                           poll};
    }
    [[nodiscard]] BoundBinding bind_catalogue(history::TurnTable* table,
                                              history::CutAuthority const* cut,
                                              model::HostCataloguePrepared receipt,
                                              std::uint32_t timeout, bool poll) const {
        auto observed = current(table, cut);
        if (!observed)
            return observed;
        return bind_receipt(preparation_.policy, projection_.right, layout(),
                            transfer::move(receipt), timeout, poll);
    }
    // The selected model's initial count plan and retained generation must
    // name the very same request, active R and catalogue generation.
    [[nodiscard]] std::optional<model::BoundRetainedCount>
    bind_count(history::TurnTable* table, history::CutAuthority const* cut,
               model::HostCataloguePrepared const* receipt, std::uint32_t timeout) const {
        namespace m = model;
        if (!current(table, cut) || !timeout || receipt->admission.code != m::HostCatalogCode::ok ||
            !receipt->admission.storage ||
            receipt->admission.result.decision.code != m::policy::Code::ok ||
            !receipt->admission.replay_pin || !receipt->prepared || !receipt->prepared->input ||
            receipt->failure || receipt->attempt.value)
            return {};
        auto const* budget = &receipt->prepared->budget.count;
        auto const* generation = &*receipt->prepared->input;
        auto const* policy = &preparation_.policy;
        if (!budget->plan.measured || budget->plan.policy.count == m::budget::CountAction::local ||
            !budget->plan.policy.terms || !budget->seed ||
            budget->seed->terms != *budget->plan.policy.terms || !budget->seed->right ||
            budget->seed->right != generation->right || !budget->seed->catalog ||
            !generation->catalog || budget->seed->catalog->owner != generation->catalog->owner ||
            budget->seed->catalog->endpoint != generation->catalog->endpoint ||
            budget->seed->catalog->generation != generation->catalog->generation ||
            budget->seed->catalog->digest != generation->catalog->digest ||
            budget->seed->generation_call || budget->seed->endpoint != generation->endpoint ||
            generation->endpoint != policy->endpoint ||
            generation->catalog->endpoint != policy->endpoint ||
            generation->catalog->generation != policy->generation ||
            generation->catalog->digest != policy->digest ||
            budget->seed->active_input != projection_.right ||
            generation->active_input != projection_.right)
            return {};
        return m::BoundRetainedCount{*budget->seed, layout(), timeout};
    }
    using Binding = std::variant<model::GenerateOpening, history::TableOutcome,
                                 model::HostCataloguePrepared, model::Failure>;
    [[nodiscard]] Binding bind(history::TurnTable* table, history::CutAuthority const* cut,
                               model::HostCataloguePrepared receipt, model::MountRequest mount,
                               std::uint32_t timeout, bool poll) const {
        auto bound = bind_catalogue(table, cut, transfer::move(receipt), timeout, poll);
        if (std::holds_alternative<history::TableOutcome>(bound))
            return std::get<history::TableOutcome>(transfer::move(bound));
        if (std::holds_alternative<model::HostCataloguePrepared>(bound))
            return std::get<model::HostCataloguePrepared>(transfer::move(bound));
        if (std::holds_alternative<model::Failure>(bound))
            return std::get<model::Failure>(transfer::move(bound));
        auto value = std::get<model::BoundGenerateOpening>(transfer::move(bound));
        if (mount.endpoint() != value.seed.endpoint)
            return model::host_failure(model::FailureKind::invalid_request,
                                       model::Extent::not_submitted,
                                       "retained prompt receipt binding changed");
        return model::GenerateOpening{std::exchange(value.seed, {}),
                                      std::exchange(value.projection, {}),
                                      transfer::move(mount),
                                      {},
                                      value.timeout_ms,
                                      value.poll};
    }
    [[nodiscard]] model::CountProjection layout() const {
        return model::CountProjection{0, "[]", projection_.stable, {}, {}, projection_.right};
    }
};
}
