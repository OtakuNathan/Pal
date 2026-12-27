#pragma once

// Private helpers of the comparable-evidence v1 artifact. python_boundary_evidence
// is the sole format owner: producers and consumers use only the declarations in
// pal_native/fixture_contract.hpp; the names and framing below stay internal to this
// module's writer (Python) and reader (C++) implementations.

#include "pal_native/fixture_contract.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pal::native_v1::evidence_v1 {

inline constexpr std::string_view kFormat = "pal-native-evidence/v1";
inline constexpr std::string_view kHeaderName = "run.v1";
inline constexpr std::string_view kLockName = "owner.v1";
inline constexpr std::string_view kAbortName = "aborted.v1";
inline constexpr std::string_view kCutName = "cut.v1";
inline constexpr std::string_view kLaneSuffix = ".v1";
inline constexpr std::string_view kRecordPrefix = "R1";
inline constexpr std::string_view kFormatKey = "format";
inline constexpr std::string_view kCompleteKey = "complete";
inline constexpr std::string_view kIncarnationsKey = "incarnations";
inline constexpr std::string_view kCountPrefix = "count";
inline constexpr std::string_view kCutCountPrefix = "cut";

// Declaration order of EvidenceLane; the reader yields incarnations lane by lane.
inline constexpr std::array<std::string_view, 7> kLanes{"resident", "history",  "provider", "tool",
                                                        "outbox",   "delivery", "closure"};

std::string incarnation_directory(std::uint64_t incarnation);
std::string lane_file(std::string_view lane);
std::int64_t lane_ordinal(std::string_view lane) noexcept;

// IEEE CRC-32 of one record line prefix, lowercase and zero padded.
std::uint32_t crc32(std::string_view bytes) noexcept;
std::string crc32_hex(std::string_view bytes);
bool is_utf8(std::string_view text) noexcept;

// v1 spellings. Comparable evidence compares declaration spellings, never tags.
std::string_view script_name(Replay script) noexcept;
std::string_view wire_name(Wire wire) noexcept;
std::optional<Replay> parse_script(std::string_view name) noexcept;
std::optional<Wire> parse_wire(std::string_view name) noexcept;
std::string_view turn_kind_name(TurnKind kind) noexcept;
std::string_view mark_name(Mark mark) noexcept;
std::string_view operation_name(TraceOp op) noexcept;
std::string_view admission_name(Admission admission) noexcept;
std::string_view reduction_name(Reduction reduction) noexcept;
std::string_view phase_name(ObservedPhase phase) noexcept;
std::string_view enqueue_name(Enqueue enqueue) noexcept;
std::string_view memory_name(MemoryStatus memory) noexcept;
std::string_view close_point_name(ClosePoint point) noexcept;
std::string_view exit_kind_name(ExitKind kind) noexcept;
std::string_view fault_kind_name(FaultKind kind) noexcept;
std::string_view extent_name(Extent extent) noexcept;

} // namespace pal::native_v1::evidence_v1
