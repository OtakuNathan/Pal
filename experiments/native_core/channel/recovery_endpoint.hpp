#pragma once
#include "local_endpoint.hpp"

namespace pal::native_v1::channel {
// Explicit wizard recovery configuration, separate from resident startup.
enum class RecoveryConfigStage {
    root,
    clock,
    open,
    begin,
    inspect,
    identity,
    write,
    inventory,
    commit
};
enum class RecoveryConfigExtent { not_applied, committed, unknown };
struct RecoveryConfigFailure {
    RecoveryConfigStage stage;
    int sqlite_code{};
    int cleanup_code{};
    RecoveryConfigExtent extent = RecoveryConfigExtent::not_applied;
};
using RecoveryConfigResult = std::variant<LocalSocketDeclaration, RecoveryConfigFailure>;
// The caller holds the exclusive runtime-root lease. The only permitted
// write is the existing wizard's fixed recovery socket declaration.
[[nodiscard]] RecoveryConfigResult ensure_recovery_endpoint(std::string root);
}
