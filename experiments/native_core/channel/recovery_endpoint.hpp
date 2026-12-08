#pragma once
#include <cstdint>
#include <string>
#include <variant>

namespace pal::native_v1::channel {
// Cold recovery-socket configuration. No provider credentials, callbacks,
// network connection, or delivery authority are exposed by this value.
struct RecoveryEndpoint {
  std::string root, endpoint, binding;
  std::uint64_t unmounted{};
};
enum class RecoveryConfigStage { root, clock, open, begin, inspect, identity, write, inventory, commit };
enum class RecoveryConfigExtent { not_applied, committed, unknown };
struct RecoveryConfigFailure {
  RecoveryConfigStage stage;
  int sqlite_code{};
  int cleanup_code{};
  RecoveryConfigExtent extent = RecoveryConfigExtent::not_applied;
};
using RecoveryConfigResult = std::variant<RecoveryEndpoint, RecoveryConfigFailure>;
// The caller holds the exclusive runtime-root lease. The only permitted
// write is the existing wizard's fixed recovery socket declaration.
[[nodiscard]] RecoveryConfigResult ensure_recovery_endpoint(std::string root);
}
