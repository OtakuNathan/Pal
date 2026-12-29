#pragma once
#include "../channel/human_presentation.hpp"
#include "dialogue_host.hpp"
#include <functional>

namespace pal::native_v1::bootstrap::presentation {
using Json = ir::Json;
using DiagnosticSink = std::function<bool(Json)>;
enum class DisplayKind { reply, control, reset_offer, model_advice, interrupted, failure };
struct DisplayEvent {
    DisplayKind kind;
    Json body;
};
using EventSink = std::function<bool(DisplayKind, Json)>;
enum class DisplayResult { more, quit, failed };
[[nodiscard]] Json fault_json(DialogueFault const* fault);
[[nodiscard]] inline Json fault_json(std::optional<DialogueFault> const* fault) {
    return fault_json(*fault ? &fault->value() : nullptr);
}
[[nodiscard]] Json status_json(DialogueStatus value);
[[nodiscard]] channel::HumanFrame control_text(Json event);
[[nodiscard]] Json configuration_response(ConfigurationReply reply);
[[nodiscard]] DisplayResult present(EventSink output, HumanReply value);
[[nodiscard]] channel::HumanFrames human_frames(std::vector<DisplayEvent> events,
                                                DisplayResult result, std::string prefix);
int startup_error(HumanStartupFailure failure, DiagnosticSink output);
}
