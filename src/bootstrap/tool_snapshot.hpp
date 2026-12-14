#pragma once
#include "tool_execution_port.hpp"
#include "../execution/snapshot_ledger.hpp"
namespace pal::native_v1::bootstrap {
[[nodiscard]] ToolCallResult with_snapshot(ToolCallResult, execution::snapshots::Ref);
}
