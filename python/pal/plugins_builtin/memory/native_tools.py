"""Publish the memory contract. Only the resident can bind its operation."""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
from pathlib import Path
from typing import Any

from pal.memory.guidance import MEMORY_GUIDE, archive_guide
from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION
from pal.execution.native_tool_facet import (
    FacetDeveloperGuide,
    FacetApprovalPolicy, FacetToolDescriptor, FacetToolHandler, FacetToolOutcome, FacetToolSession,
)
from pal.execution.memory_tool_models import MemoryCapabilitiesMemoryIntrospectionProviderRecallInput
from pal.execution.tool_facade import ToolGuidance
from pal.execution.tool_semantics import DIRECT_LOCAL_READ
from pal.plugins_builtin.native_tool_support import mount_native_tool_provider
from pal.shared import OPERATION_NAMESPACE, capability_action, capability_node


@capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="builtin:memory", target_kind="module")
class _MemoryDeclaration:
    module_id = "memory"

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="recall", action_name="recall",
        aliases=("recall_memory",), metadata={"omit_family_in_canonical": True},
        InputModel=MemoryCapabilitiesMemoryIntrospectionProviderRecallInput, execution=DIRECT_LOCAL_READ,
        guidance=ToolGuidance(
            search_objects=("memory", "memories", "record", "records"),
            search_terms=("search", "find", "retrieve", "lookup", "read"),
            purpose="Read durable memory by query or exact mem_ref from the active provider.",
            use_when="A durable fact, prior decision or repair experience is missing from the current context.",
            do_not_use_when="Current context already answers the question or you need live system state.",
            failure_next_steps="Use targeted queries or copy the full fact: or case: reference. A different provider requires a separate switch.",
        ),
    )
    def recall(self, call: Any) -> None:
        raise RuntimeError("Memory tools require a resident provider binding")


def _resident_only(args: dict[str, Any], context: dict[str, Any]) -> FacetToolOutcome:
    raise RuntimeError("Memory tools require a resident provider binding")


def _require_resident_root(runtime_root: Path) -> None:
    try:
        (runtime_root / "role_pack.json").lstat()
    except FileNotFoundError:
        pass
    else:
        raise ValueError("resident memory is not a role capability")


PAL_TOOL_FACET_API = 2


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    _require_resident_root(runtime_root)

    def publish(descriptor: FacetToolDescriptor, handler: FacetToolHandler) -> None:
        register(replace(descriptor, resident_recall=True), _resident_only)

    session = mount_native_tool_provider(
        publish, _MemoryDeclaration(), module_id="memory", lifecycle_scope=MODULE_TIER_CORE_FOUNDATION,
        detachable=False, actions=("recall_memory",),
    )
    return replace(session, developer_guides=(
        FacetDeveloperGuide("memory_guide", "Memory Guide", MEMORY_GUIDE, 71),
        FacetDeveloperGuide("memory_guide", "Historical dialogue lookup", archive_guide(runtime_root), 75),
    ))
