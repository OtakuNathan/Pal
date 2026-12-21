#pragma once
#include "passive_checkpoint_modules.hpp"
#include "../prompt/epoch.hpp"

namespace pal::native_v1::bootstrap {
// Only detached prompt data crosses into a history write. Never retain a
// plugin, the history write authority, or an execution callback here.
class PassivePrompt final {
    std::optional<ChecklistFacts> legacy_;
    explicit PassivePrompt(std::optional<ChecklistFacts> facts) : legacy_(std::move(facts)) {}

  public:
    static PassiveOutcome<PassivePrompt> observe(PassiveCheckpointModules const& modules) {
        auto observed = modules.checklist_facts();
        if (auto* error = std::get_if<PassiveModuleFault>(&observed))
            return std::move(*error);
        return PassivePrompt(std::get<std::optional<ChecklistFacts>>(std::move(observed)));
    }
    [[nodiscard]] std::optional<prompt::EpochFailure> contribute(history::TurnTable& records,
                                                                 prompt::EpochInput& input) && {
        if (!legacy_)
            return {};
        auto evidence = records.ordinary_checklist_evidence();
        if (auto* error = std::get_if<history::TableOutcome>(&evidence))
            return prompt::EpochFailure{prompt::EpochCode::history, *error};
        input.settled = std::get<std::vector<history::TableSelectionPin>>(std::move(evidence));
        input.checklist.emplace(
            history::prompt_context::Checklist{legacy_->active, std::move(legacy_->remaining)});
        return {};
    }
};
}
