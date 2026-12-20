"""Native Portal tool facet provider for the real builtin checklist plugin.

The checklist cursor stays process-local to the facet session. Carrying it in
the native resident checkpoint is not part of this provider.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import sys
from typing import Any

from pal.checklist.capabilities import ChecklistIntrospectionProvider
from pal.checklist.service import ChecklistService
from pal.checklist.native_service import NativeChecklistCursor
from pal.foundation.native_contracts import bind_native_factory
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


def _cursor() -> ChecklistService:
    # Standalone Python plugin hosts have no language image. An installed
    # resident must load the sibling image or reject this generation.
    language = vars(sys).get("_pal_language_image")
    if language is None:
        return ChecklistService()
    image = Path(language).with_name("_pal_checklist.so")
    if not image.is_absolute() or image.is_symlink() or image.parent.is_symlink() or not image.is_file():
        raise ImportError("Missing installed Checklist image")
    spec = spec_from_file_location("_pal_checklist", image)
    if spec is None or spec.loader is None:
        raise ImportError("Cannot load installed Checklist image")
    module = module_from_spec(spec)
    spec.loader.exec_module(module)
    factory = bind_native_factory(lambda: ((module.CHECKLIST_CURSOR_VERSION,), module.ResidentChecklist),
                                  (1,), "native Checklist cursor unavailable")
    return NativeChecklistCursor(factory(1))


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
        ChecklistIntrospectionProvider(service=_cursor()),
        module_id="checklist",
        lifecycle_scope=MODULE_TIER_DETACHABLE,
        detachable=True,
    )
    return replace(session, developer_guides=(
        FacetDeveloperGuide("operating_guidance", "Checklist Work Cursor", OPERATING_RULE, 90),
        FacetDeveloperGuide("task_flow", "Task Flow", TASK_FLOW, 91),
    ))
