#pragma once
#include "../include/pal_native/transfer.hpp"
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
using SwitchProjection =
    std::variant<model::HostCatalogueSwitchQuery, history::TableOutcome, EpochFailure>;
[[nodiscard]] inline SwitchProjection capture_switch(history::TurnTable* table,
                                                     history::CutAuthority const* cut,
                                                     SwitchProjectionInput input) {
    auto observation = observe_epoch(table, cut);
    if (std::holds_alternative<EpochFailure>(observation))
        return std::get<EpochFailure>(transfer::move(observation));
    auto epoch = std::get<EpochObservation>(transfer::move(observation));
    std::optional<ir::MessageBatch> fixed;
    if (epoch.cold()) {
        if (!input.fixed_if_cold || !*input.fixed_if_cold)
            return history::TableOutcome{history::TableCode::invalid,
                                         "cold model advice requires fixed instructions"};
        fixed.emplace(*std::exchange(input.fixed_if_cold, std::nullopt));
        if (!valid_fixed_epoch(&*fixed))
            return history::TableOutcome{history::TableCode::schema,
                                         "invalid cold model advice fixed instructions"};
    } else {
        if (input.fixed_if_cold)
            return history::TableOutcome{history::TableCode::invalid,
                                         "warm model advice cannot replace committed prompt"};
        auto pinned = table->preamble_batch(epoch.epoch, epoch.preamble);
        if (!pinned.outcome)
            return pinned.outcome;
        if (!pinned.wire)
            return history::TableOutcome{history::TableCode::unsupported,
                                         "missing fixed model-facing prompt"};
        fixed.emplace(transfer::move(pinned).wire);
    }
    auto projected = project_closed_continuity(
        table, cut, history::TurnTable::ClosedContinuityView::idle_control);
    if (std::holds_alternative<history::TableOutcome>(projected))
        return std::get<history::TableOutcome>(transfer::move(projected));
    if (std::holds_alternative<EpochFailure>(projected))
        return std::get<EpochFailure>(transfer::move(projected));
    auto closed = std::get<ClosedContinuity>(transfer::move(projected));
    auto const* target = &input.policy.endpoint;
    std::vector<ir::MessageBatch> leading{*fixed};
    if (closed.seed)
        leading.push_back(std::exchange(closed.seed, {}));
    model::budget::Input full{
        {*target, ""},
        std::string{},
        "[]",
        ir::StableBatchList(transfer::move(leading), std::exchange(closed.series, {})),
        ""};
    full.surface.emplace(input.surface);
    model::budget::Input base{
        {*target, ""}, std::string{}, "[]", ir::StableBatchList({*transfer::move(fixed)}), ""};
    base.surface.emplace(std::exchange(input.surface, {}));
    return model::HostCatalogueSwitchQuery{std::exchange(input.policy, {}),
                                           {transfer::move(full), input.limits},
                                           transfer::move(base),
                                           closed.handoff,
                                           closed.incompatible};
}
}
