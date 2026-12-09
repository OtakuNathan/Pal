#pragma once
#include <cstdint>
#include <string>
#include <variant>

namespace pal::native_v1::channel {
// A cold socket binding, not a provider callback or transport authority.
struct LocalSocketDeclaration {
  std::string root, endpoint, binding;
  std::uint64_t unmounted{};
};
enum class LocalMountMode { recovery, configured };
enum class LocalSelectionCode { storage, missing, unsupported, ambiguous, binding };
struct LocalSelectionFailure {
  LocalSelectionCode code;
  int sqlite_code{};
};
using LocalSelection = std::variant<LocalSocketDeclaration, LocalSelectionFailure>;
}
