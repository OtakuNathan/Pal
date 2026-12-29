#include "demo_input.hpp"

namespace pal::native_v1::demo {
namespace {

constexpr RunMode kModes[] = {RunMode::native, RunMode::differential, RunMode::measure};
constexpr Replay kScripts[] = {
    Replay::ordinary,           Replay::priority_and_barriers, Replay::stale_teardown,
    Replay::stop_before_accept, Replay::stop_after_accept,     Replay::restart,
    Replay::revoked_tool,       Replay::outbox_rejection,      Replay::remote_failure,
    Replay::transport_loss,     Replay::long_history};
constexpr Wire kWires[] = {Wire::openai_completion, Wire::anthropic_messages};

template <class T, std::size_t N>
std::optional<T> lookup(T const (&values)[N], std::string_view name,
                        std::string_view (*spelling)(T)) {
    for (T const value : values) {
        if (spelling(value) == name) {
            return value;
        }
    }
    return std::nullopt;
}

} // namespace

std::string_view mode_name(RunMode mode) {
    switch (mode) {
    case RunMode::native:
        return "native";
    case RunMode::differential:
        return "differential";
    case RunMode::measure:
        return "measure";
    }
    return "unknown";
}

std::string_view script_name(Replay script) {
    switch (script) {
    case Replay::ordinary:
        return "ordinary";
    case Replay::priority_and_barriers:
        return "priority_and_barriers";
    case Replay::stale_teardown:
        return "stale_teardown";
    case Replay::stop_before_accept:
        return "stop_before_accept";
    case Replay::stop_after_accept:
        return "stop_after_accept";
    case Replay::restart:
        return "restart";
    case Replay::revoked_tool:
        return "revoked_tool";
    case Replay::outbox_rejection:
        return "outbox_rejection";
    case Replay::remote_failure:
        return "remote_failure";
    case Replay::transport_loss:
        return "transport_loss";
    case Replay::long_history:
        return "long_history";
    }
    return "unknown";
}

std::string_view wire_name(Wire wire) {
    switch (wire) {
    case Wire::openai_completion:
        return "openai_completion";
    case Wire::anthropic_messages:
        return "anthropic_messages";
    }
    return "unknown";
}

std::string_view usage_line() {
    return "pal-native-demo <native|differential|measure> <script> <wire>";
}

bool selection_supported(RunMode mode, Replay script) {
    switch (mode) {
    case RunMode::measure:
        return script == Replay::long_history;
    case RunMode::differential:
        return script != Replay::long_history;
    case RunMode::native:
        // A single native writer only: the restart program needs two supervised writers
        // and the reference comparison.
        return script != Replay::restart;
    }
    return false;
}

std::optional<DemoInput> parse_arguments(std::span<std::string const> arguments,
                                         std::string& diagnostic) {
    if (arguments.size() != kPositionalArguments) {
        diagnostic = "expected " + std::to_string(kPositionalArguments) +
                     " arguments (<mode> <script> <wire>), received " +
                     std::to_string(arguments.size());
        return std::nullopt;
    }
    auto const mode = lookup(kModes, arguments[0], &mode_name);
    if (!mode) {
        diagnostic = "unknown mode '" + arguments[0] + "'";
        return std::nullopt;
    }
    auto const script = lookup(kScripts, arguments[1], &script_name);
    if (!script) {
        diagnostic = "unknown script '" + arguments[1] + "'";
        return std::nullopt;
    }
    auto const wire = lookup(kWires, arguments[2], &wire_name);
    if (!wire) {
        diagnostic = "unknown wire '" + arguments[2] + "'";
        return std::nullopt;
    }
    if (!selection_supported(*mode, *script)) {
        diagnostic = "mode '" + std::string{mode_name(*mode)} + "' does not run script '" +
                     std::string{script_name(*script)} + "'";
        return std::nullopt;
    }
    return DemoInput{*mode, ReplayInput{*script, *wire}, kLimits};
}

} // namespace pal::native_v1::demo
