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
};
// A nonterminal legacy message boundary in the socket presentation protocol.
struct MessageEnd {};
using HumanFrame = std::variant<TextDelta, Completed, PresentationFailure, MessageEnd>;
using HumanFrames = std::vector<HumanFrame>;
}
