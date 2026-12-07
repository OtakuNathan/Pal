#pragma once
#include "epoch.hpp"
#include "continuity_projection.hpp"
#include "pal_native/model_host_values.hpp"

namespace pal::native_v1::prompt {
// Read-only advice consumes two actual native pins: the fixed surface and
// that same surface followed by the complete closed semantic history. It
// is unscoped and carries no generation authority or provider transport.
struct SwitchProjectionInput {
  model::HostGenerationPolicyQuery policy;
  model::budget::Surface surface;
  model::budget::Limits limits;
  std::optional<ir::MessageBatch> fixed_if_cold;
};
using SwitchProjection = std::variant<model::HostCatalogueSwitchQuery, history::TableOutcome, EpochFailure>;
[[nodiscard]] inline SwitchProjection capture_switch(history::TurnTable& table, history::CutAuthority const& cut, SwitchProjectionInput input) {
  auto observation = observe_epoch(table, cut);
  if(auto* error = std::get_if<EpochFailure>(&observation)) return *error;
  auto epoch = std::get<EpochObservation>(std::move(observation));
  ir::MessageBatch fixed;
  if(epoch.cold()) {
    if(!input.fixed_if_cold || !*input.fixed_if_cold)
      return history::TableOutcome{history::TableCode::invalid, "cold model advice requires fixed instructions"};
    fixed = std::move(*input.fixed_if_cold);
    for(auto const& message : *fixed)
      if((message.role != ir::Role::system && message.role != ir::Role::developer) || message.prompt_region != ir::Region::stable_system ||
         message.state != ir::State::complete || message.replay || message.controls.has_effort() ||
         std::any_of(message.parts.begin(), message.parts.end(), [](auto const& part) { return !std::holds_alternative<ir::Text>(part); }))
        return history::TableOutcome{history::TableCode::schema, "invalid cold model advice fixed instructions"};
  } else {
    if(input.fixed_if_cold) return history::TableOutcome{history::TableCode::invalid, "warm model advice cannot replace committed prompt"};
    auto pinned = table.preamble_batch(epoch.epoch, epoch.preamble);
    if(!pinned.outcome) return pinned.outcome;
    if(!pinned.wire) return history::TableOutcome{history::TableCode::unsupported, "missing fixed model-facing prompt"};
    fixed = std::move(pinned.wire);
  }
  auto history = table.idle_model_projection();
  if(!history.outcome) return history.outcome;
  auto continuity = project_continuity(table);
  if(!continuity.wire.outcome) return continuity.wire.outcome;
  auto const& target = input.policy.endpoint;
  std::vector<ir::MessageBatch> leading{fixed};
  if(continuity.wire.messages) leading.push_back(std::move(continuity.wire.messages));
  history.handoff |= continuity.wire.facts.native_window;
  history.incompatible |= continuity.wire.facts.unbound_reasoning;
  model::budget::Input full{{target, ""}, std::string{}, "[]", ir::StableBatchList(std::move(leading), std::move(history.series)), ""};
  full.surface = input.surface;
  model::budget::Input base{{target, ""}, std::string{}, "[]", ir::StableBatchList({std::move(fixed)}), ""};
  base.surface = std::move(input.surface);
  return model::HostCatalogueSwitchQuery{std::move(input.policy), {std::move(full), input.limits}, std::move(base), history.handoff, history.incompatible};
}
}
