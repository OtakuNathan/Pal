#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "passive_checkpoint_modules.hpp"
#include "../prompt/epoch.hpp"

namespace pal::native_v1::bootstrap {
// Only detached prompt data crosses into a history write. Never retain a
// plugin, the history write authority, or an execution callback here.
class PassivePrompt final {
    std::optional<ChecklistFacts> legacy_;
    explicit PassivePrompt(std::optional<ChecklistFacts> facts) : legacy_(transfer::move(facts)) {}

  public:
    static PassiveOutcome<PassivePrompt> observe(PassiveCheckpointModules const* modules) {
        auto observed = modules->checklist_facts();
        if (std::holds_alternative<PassiveModuleFault>(observed))
            return std::get<PassiveModuleFault>(transfer::move(observed));
        return PassivePrompt(std::get<std::optional<ChecklistFacts>>(transfer::move(observed)));
    }
    [[nodiscard]] std::variant<prompt::EpochInput, prompt::EpochFailure>
    contribute(history::TurnTable* records, prompt::EpochInput input) && {
        if (!legacy_)
            return input;
        auto evidence = records->ordinary_checklist_evidence();
        if (std::holds_alternative<history::TableOutcome>(evidence))
            return prompt::EpochFailure{prompt::EpochCode::history,
                                        std::get<history::TableOutcome>(transfer::move(evidence))};
        lease::access::make_rw(input.settled)
            .assign(std::get<std::vector<history::TableSelectionPin>>(transfer::move(evidence)));
        input.checklist.emplace(history::prompt_context::Checklist{
            legacy_->active, std::exchange(legacy_->remaining, {})});
        return input;
    }
};
}
