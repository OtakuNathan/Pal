#pragma once

// Shared by the typed Execution result rules and the history/model IR.
// Keep the existing ir::Effect type identity and ordinal relation.
namespace pal::native_v1::ir {
enum class Effect { none, not_started, not_applied, applied, unknown };
}
