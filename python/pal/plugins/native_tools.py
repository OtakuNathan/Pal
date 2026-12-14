"""Declare the plugin management contract. The resident owns its effects."""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
import os
from pathlib import Path
from typing import Any

from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.native_tool_facet import (
    FacetApprovalPolicy, FacetToolDescriptor, FacetToolHandler, FacetToolOutcome, FacetToolSession,
)
from pal.execution.tool_registry import compile_registry_generation
from pal.plugins.capabilities import PluginsIntrospectionProvider
from pal.plugins_builtin.native_tool_support import facet_descriptor
from pal.shared import OPERATION_NAMESPACE, capability_node


@capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="builtin:plugins",
                 target_kind="module", path_module_id="plugin")
class _ManagementDeclaration:
    module_id = "plugins"
    manage = PluginsIntrospectionProvider.manage


def _resident_only(args: dict[str, Any], context: dict[str, Any]) -> FacetToolOutcome:
    raise RuntimeError("Plugin management requires the resident lifecycle owner")


PAL_TOOL_FACET_API = 2


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    if "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN" in os.environ:
        raise ValueError("Plugin management is unavailable to roles")
    try:
        (runtime_root / "role_pack.json").lstat()
    except FileNotFoundError:
        pass
    else:
        raise ValueError("Plugin management is unavailable to roles")
    subtree = compile_provider_subtree(
        _ManagementDeclaration(), module_id="plugins", lifecycle_scope=MODULE_TIER_CORE_FOUNDATION, detachable=False,
    )
    generation = compile_registry_generation(generation_id=1, mounted_subtrees={"plugins": subtree})
    alias = "manage_plugin"
    record = generation.indirect_aliases[alias]
    register(replace(facet_descriptor(record, generation), resident_management=True), _resident_only)
    return FacetToolSession(search_records={alias: generation.search_records[alias]})
