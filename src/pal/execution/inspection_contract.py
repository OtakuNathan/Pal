"""Shared discovery declaration for the execution registry owner."""
from collections.abc import Callable
from typing import Any, TypeVar

from pal.execution.tool_facade import ToolGuidance
from pal.shared import INTROSPECTION_NAMESPACE, capability_action


_F = TypeVar("_F", bound=Callable[..., Any])
execution_inspection: Callable[[_F], _F] = capability_action(
    namespace=INTROSPECTION_NAMESPACE,
    scope="module",
    action_name="show",
    guidance=ToolGuidance(
        search_objects=('state', 'states'),
        search_terms=('status', 'show', 'get', 'count', 'counts', 'tool', 'tools', 'capability', 'capabilities',),
        purpose="Show execution runtime state — capability count and tool count.",
        use_when='Diagnosing whether all expected capabilities are mounted. Checking if a capability generation swap occurred. If counts differ from expectations, inspect observe_core for module lifecycle state and search_tools for the current registry; counts alone do not identify a missing capability.',
        do_not_use_when="Browsing or searching capabilities (use search_tools; supply domain alone for its directory).",
        failure_next_steps="Read-only diagnostic. If counts look wrong, a module may have failed to mount — check observe_core for detached modules.",
    ),
    aliases=("inspect_execution_state",),
)
