#pragma once

#include "pal_native/demo.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace pal::native_v1::demo {

// Fixed finite experiment capacities. The CLI exposes no option for them, so every
// run uses the same bounds and queue pressure stays reproducible.
inline constexpr std::size_t kQueuedUsers = 8;
inline constexpr std::size_t kQueuedEvents = 64;
inline constexpr std::size_t kOutstandingEffects = 16;
inline constexpr std::size_t kEdgeCapacity = 16;
inline constexpr Limits kLimits{kQueuedUsers, kQueuedEvents, kOutstandingEffects};
// Positional arguments after the executable name: <mode> <script> <wire>.
inline constexpr std::size_t kPositionalArguments = 3;

std::string_view mode_name(RunMode mode);
std::string_view script_name(Replay script);
std::string_view wire_name(Wire wire);
std::string_view usage_line();

// A selection is only runnable in the mode that produces its evidence: measure is
// limited to the long fixture, differential to the scripts compared against the
// production Python path, and native runs any named script without a reference
// writer (except restart, which needs two supervised writers).
bool selection_supported(RunMode mode, Replay script);

// Parse "<native|differential|measure> <script> <wire>" without touching the
// filesystem, bootstrap or the environment. Unknown names, wrong arity and an
// unsupported mode/script pair yield nullopt plus a diagnostic so the caller can
// fail before any state is opened.
std::optional<DemoInput> parse_arguments(std::span<std::string const> arguments,
                                         std::string& diagnostic);

} // namespace pal::native_v1::demo
