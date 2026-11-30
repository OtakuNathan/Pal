#pragma once

#include <span>
#include <string>
#include <string_view>

namespace pal::native_v1::demo {

// Private experiment process protocol used only by the restart script: the demo
// re-executes its own binary as one supervised writer incarnation, so a durable point
// is abandoned by terminating that process and never by a clean save. The token is
// not a user mode: parse_arguments rejects it and main intercepts it first.
inline constexpr std::string_view kIncarnationCommand = "__native-incarnation";
// Marker a writer publishes (atomic rename, lowercase corpus SHA-256 plus LF) only
// after the durable round point and its own evidence cut are recoverable, then waits
// for the driver to terminate it.
inline constexpr std::string_view kRestartMarkerName = "restart-ready.v1";
inline constexpr std::string_view kStopPhase = "stop";
inline constexpr std::string_view kRestorePhase = "restore";

// Arguments after kIncarnationCommand:
//   <stop|restore> <root> <evidence> <corpus-file> <sha256> <script> <wire> <first-input>
// The stop phase blocks until the driver terminates it; the restore phase restores the
// same private point, closes cleanly and returns the process exit code.
int run_incarnation(std::span<std::string const> arguments);

} // namespace pal::native_v1::demo
