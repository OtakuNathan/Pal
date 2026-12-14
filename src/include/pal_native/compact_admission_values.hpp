#pragma once
#include <cstdint>
#include <string_view>

namespace pal::native_v1::model::compact {
using Tokens = std::uint64_t;
struct TokenCount {
    Tokens value;
};
enum class Action {
    refused,
    prepare_pending,
    count_pending,
    describe,
    submit,
    verify_successor,
    complete,
    check_binding
};
enum class FailureDisposition { ordinary, premium, invalid };
struct Step {
    Action action;
    Tokens target{};
    std::string_view diagnostic{};
};
struct AttemptId {
    std::uint64_t value;
    friend bool operator==(AttemptId, AttemptId) = default;
};
enum class CountStage { source, pending, successor };
struct Facts {
    Tokens window{}, maximum{}, standard{}, estimate{}, target{};
};
inline constexpr bool needs_pending_count(Tokens estimate, Tokens target) noexcept {
    return target && estimate > target;
}
struct CountTerms {
    AttemptId attempt;
    CountStage stage;
    Tokens target;
};
struct CountReceipt {
    Step step;
    Tokens input_tokens{};
};
enum class ProgramEffect { invalid, source, pending, describe, submit, successor, binding };
enum class OwnedOp { describe_source, describe_pending, submit };
enum class ControlAction { described, submitted, check_binding, complete_binding };
struct Control {
    AttemptId attempt;
    ControlAction action;
    bool same_adapter;
};
struct Finish {
    AttemptId attempt;
    bool possibly_submitted;
};
}
