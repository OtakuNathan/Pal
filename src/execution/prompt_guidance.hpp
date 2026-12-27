#pragma once
#include <string_view>

namespace pal::native_v1::execution::guidance {
inline constexpr std::string_view routing = R"(Invoke directly exposed tools by name.
Use search_tools to discover capabilities and available domains.
Use man_tool when a known tool's contract is missing or unclear.
Invoke indirect tools through call_tool(name=..., args=...).

Use returned guidance when its conditions match the current task.
Inspect failures and execution effects before deciding how to proceed.

Group tool calls when their arguments and execution decisions are
already known. Wait for earlier results when they determine whether
or how to proceed. Execution manages concurrency and serialization.

For host configuration, use the Pal CLI with an explicit --runtime-root.
Consult the self-maintenance skill when needed.
Verify changes against the active runtime after activation.)";
}
