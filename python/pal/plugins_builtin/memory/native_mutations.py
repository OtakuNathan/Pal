"""Explicit write declarations. Dispatch and mutation custody belong to the resident."""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
from pathlib import Path

from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetToolDescriptor, FacetToolHandler, FacetToolSession
from pal.execution.tool_registry import compile_registry_generation
from pal.memory.mutation_actions import delete_action, update_action, write_action
from pal.plugins_builtin.memory.native_tools import _MemoryDeclaration, _require_resident_root, _resident_only
from pal.plugins_builtin.native_tool_support import facet_descriptor
from pal.shared import OPERATION_NAMESPACE, capability_node


@capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="builtin:memory", target_kind="module")
class _MutationDeclaration:
    module_id = "memory"
    recall = _MemoryDeclaration.recall

    @write_action
    def write(self, call: object) -> None:
        raise RuntimeError("Memory tools require a resident provider binding")

    @update_action
    def update(self, call: object) -> None:
        raise RuntimeError("Memory tools require a resident provider binding")

    @delete_action
    def delete(self, call: object) -> None:
        raise RuntimeError("Memory tools require a resident provider binding")


PAL_TOOL_FACET_API = 2


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    _require_resident_root(runtime_root)
    subtree = compile_provider_subtree(
        _MutationDeclaration(), module_id="memory", lifecycle_scope=MODULE_TIER_CORE_FOUNDATION, detachable=False,
    )
    generation = compile_registry_generation(generation_id=1, mounted_subtrees={"memory": subtree})
    aliases = ("remember_memory", "update_memory", "forget_memory")
    for alias in aliases:
        record = generation.indirect_aliases[alias]
        if not record.native_function or record.is_mcp:
            raise ValueError("memory action must be a native function")
        descriptor = replace(facet_descriptor(record, generation), mode="direct", resident_mutation=True)
        register(descriptor, _resident_only)
    return FacetToolSession(search_records={alias: generation.search_records[alias] for alias in aliases})
