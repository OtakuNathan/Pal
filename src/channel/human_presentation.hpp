#pragma once
#include <string>
#include <variant>
#include <vector>

namespace pal::native_v1::channel {
// Detached presentation only, never a provider response, tool invocation,
// or a model message. Transport adapters render these owning values.
struct TextDelta {
    std::string text;
};
// Owner-authored human control presentation and the exact existing diagnostic
// projection. The physical adapter selects text, never parses the diagnostic
// or reconstructs a control action. Ordinary model text is always TextDelta.
struct ControlText {
    std::string human, diagnostic;
};
enum class CompletionKind { control, generation };
enum class FinishReason { stop, interrupted };
struct Completed {
    CompletionKind kind;
    FinishReason reason;
};
enum class FailureKind { terminal, generation };
struct PresentationFailure {
    FailureKind kind;
    std::string diagnostic;
    // Optional owner-authored display text. Keep the machine diagnostic intact.
    std::string human{};
};
// A nonterminal legacy message boundary in the socket presentation protocol.
struct MessageEnd {};
// A detached public interaction projection. The control owner retains
// the token-to-action table; no actionable payload enters this frame.
enum class InteractionMode { open, update, resolve };
struct InteractiveCard {
    InteractionMode mode;
    std::string projection;
};
using HumanFrame = std::variant<TextDelta, Completed, PresentationFailure, MessageEnd,
                                InteractiveCard, ControlText>;
using HumanFrames = std::vector<HumanFrame>;
}
