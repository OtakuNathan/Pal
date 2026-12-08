#pragma once
#include "model_projection.hpp"
#include "epoch.hpp"

namespace pal::native_v1::prompt {
// Read-only side projection. Holds immutable semantic L and a separately
// sealed R, never an active history record, mutable table borrow or tool
// execution surface.
class TransientProjection {
  EpochObservation epoch_;
  history::TableNumber selection_;
  ir::BatchSeries series_;
  model::HostCataloguePreparation preparation_;
  model::CountProjection layout_;
  TransientProjection(EpochObservation epoch, history::TableNumber selection, ir::BatchSeries series, model::HostCataloguePreparation preparation,
                      model::CountProjection layout)
      : epoch_(std::move(epoch)), selection_(selection), series_(std::move(series)), preparation_(std::move(preparation)), layout_(std::move(layout)) {}

public:
  using Result = std::variant<TransientProjection, history::TableOutcome, EpochFailure>;
  [[nodiscard]] static Result capture(history::TurnTable& table, history::CutAuthority const& cut, EpochObservation expected,
                                      std::vector<EpochContribution> authors, std::string message, std::string question,
                                      model::HostGenerationPolicyQuery policy, model::budget::Surface surface, model::budget::Limits limits) {
    auto observed = observe_epoch(table, cut);
    if(auto* error = std::get_if<EpochFailure>(&observed)) return *error;
    auto epoch = std::get<EpochObservation>(std::move(observed));
    if(!expected.same(epoch)) return history::TableOutcome{history::TableCode::stale, "side-question epoch changed"};
    ir::MessageBatch fixed;
    if(epoch.cold()) {
      auto candidate = prepare_fixed_epoch(epoch.epoch, std::move(authors));
      if(auto* error = std::get_if<EpochFailure>(&candidate)) return *error;
      fixed = std::get<ir::MessageBatch>(std::move(candidate));
    } else {
      auto pinned = table.preamble_batch(epoch.epoch, epoch.preamble);
      if(!pinned.outcome) return pinned.outcome;
      fixed = std::move(pinned.wire);
    }
    if(!fixed || !valid_fixed_epoch(fixed)) return history::TableOutcome{history::TableCode::schema, "invalid side-question preamble"};
    auto history = table.idle_model_projection(history::ProjectionScope::ordinary);
    if(!history.outcome) return history.outcome;
    auto continuity = project_continuity(table);
    if(!continuity.wire.outcome) return continuity.wire.outcome;
    std::vector<ir::MessageBatch> leading{std::move(fixed)};
    if(continuity.wire.messages) leading.push_back(std::move(continuity.wire.messages));
    // The human side question is text only. No model result can create
    // another operation, and no side input is published to history.
    ir::Message user;
    user.role = ir::Role::user;
    user.message_id = std::move(message);
    user.semantic_kind = "user_request";
    user.prompt_region = ir::Region::active_input;
    user.parts.emplace_back(
        ir::Text{"This is a one-shot side question, not a continuing conversation. Prefer answering directly from the available context. "
                 "Do not modify files, configuration or runtime state, send messages, or perform any other operation with write side effects. "
                 "If a change is needed, explain the recommendation and leave execution to the main conversation.\n\nUser question:\n" +
                 question});
    auto sealed = ir::NativeValues::seal_messages({std::move(user)});
    if(auto* error = std::get_if<ir::Error>(&sealed)) return history::TableOutcome{history::TableCode::schema, "side-question message refused"};
    auto frozen = ir::NativeValues::compose_input({{std::get<ir::MessageBatch>(std::move(sealed)), 0, 1, ir::Region::active_input}});
    if(!std::holds_alternative<ir::FrozenInput>(frozen)) return history::TableOutcome{history::TableCode::schema, "side-question input refused"};
    auto active = ir::NativeValues::as_active_input(std::get<ir::FrozenInput>(std::move(frozen)));
    if(!std::holds_alternative<ir::ActiveInput>(active)) return history::TableOutcome{history::TableCode::schema, "side-question active input refused"};
    auto right = std::get<ir::ActiveInput>(std::move(active));
    auto stable = ir::StableBatchList(std::move(leading), history.series);
    model::budget::Input budget{
        {policy.endpoint, surface.logical_scope_id}, model::budget::BoundaryProfile{policy.generation, policy.digest}, "[]", stable, ""};
    budget.active_input = right;
    budget.surface = std::move(surface);
    model::CountProjection layout{0, "[]", std::move(stable)};
    layout.active_input = right;
    model::HostCataloguePreparation preparation{std::move(policy), {std::move(budget), limits}, false, true, true, true};
    preparation.require_active_route = true;
    return TransientProjection(std::move(epoch), history.selection, std::move(history.series), std::move(preparation), std::move(layout));
  }
  [[nodiscard]] model::HostCataloguePreparation preparation() const { return preparation_; }
  [[nodiscard]] ModelProjection::BoundBinding bind(history::TurnTable& table, history::CutAuthority const& cut, model::HostCataloguePrepared receipt,
                                                   std::uint32_t timeout, bool poll) const {
    auto observed = observe_epoch(table, cut);
    auto* epoch = std::get_if<EpochObservation>(&observed);
    if(!epoch || !epoch_.same(*epoch)) return history::TableOutcome{history::TableCode::stale, "side-question epoch changed"};
    auto history = table.idle_model_projection(history::ProjectionScope::ordinary);
    if(!history.outcome) return history.outcome;
    if(history.selection.value != selection_.value || history.series != series_)
      return history::TableOutcome{history::TableCode::stale, "side-question history changed"};
    return ModelProjection::bind_receipt(preparation_.policy, layout_.active_input, layout_, std::move(receipt), timeout, poll);
  }
};
}
