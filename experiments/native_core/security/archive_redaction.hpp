#pragma once
#include <string>
#include <variant>

namespace pal::native_v1::security {
// Only the detached searchable copy is transformed; recovery remains exact.
enum class ArchiveRedactionFailure { pattern_unavailable, invalid_text, resource_limit };
using ArchiveRedaction = std::variant<std::string, ArchiveRedactionFailure>;
[[nodiscard]] ArchiveRedaction redact_archive_text(std::string text);
}
