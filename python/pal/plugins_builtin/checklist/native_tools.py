"""Native Portal tool facet provider for the real builtin checklist plugin.

The checklist cursor stays process-local to the facet session. Carrying it in
the native resident checkpoint is not part of this provider.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
from pathlib import Path
from typing import Any

from pal.checklist.capabilities import ChecklistIntrospectionProvider
from pal.checklist.service import ChecklistService
from pal.checklist.guidance import OPERATING_RULE, TASK_FLOW
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution.native_tool_facet import (
    FacetDeveloperGuide,
    FacetApprovalPolicy,
    FacetToolDescriptor,
    FacetToolHandler,
    FacetToolSession,
)
from pal.plugins_builtin.native_tool_support import mount_native_tool_provider


def _deny_approval(descriptor: FacetToolDescriptor, args: dict[str, Any], ctx: dict[str, Any]) -> bool:
    # No admitted checklist action is approval-gated. If one is ever declared
    # so, it fails closed instead of running on an unset policy.
    return False


PAL_TOOL_FACET_API = 2


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    """Mount the real builtin checklist tools for one private runtime root."""
    del runtime_root  # the cursor is not stored under the runtime root
    set_approval_policy(_deny_approval)

    def publish(descriptor: FacetToolDescriptor, handler: FacetToolHandler) -> None:
        if descriptor.alias in {"upsert_checklist", "complete_checklist_step", "close_checklist"}:
            descriptor = replace(descriptor, echo_tag="checklist")
        register(descriptor, handler)

    session = mount_native_tool_provider(
        publish,
        ChecklistIntrospectionProvider(service=ChecklistService()),
        module_id="checklist",
        lifecycle_scope=MODULE_TIER_DETACHABLE,
        detachable=True,
    )
    return replace(session, developer_guides=(
        FacetDeveloperGuide("operating_guidance", "Checklist Work Cursor", OPERATING_RULE, 90),
        FacetDeveloperGuide("task_flow", "Task Flow", TASK_FLOW, 91),
    ))
