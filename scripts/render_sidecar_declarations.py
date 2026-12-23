"""Build static declarations for host-owned routes without opening a runtime."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from dataclasses import replace
from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION
from pal.execution.native_tools import NATIVE_EXECUTION_ALIASES, _NativeExecutionProvider
from pal.execution.native_tool_facet import FacetToolSession
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.tool_registry import compile_registry_generation
from pal.plugins_builtin.native_tool_support import facet_descriptor

from pal.plugins.native_tools import register_native_tools
from pal.plugins_builtin.memory.native_tools import register_native_tools as register_memory
from pal.plugins_builtin.memory.native_mutations import register_native_tools as register_mutations
from pal.plugins_builtin.checklist.native_tools import register_native_tools as register_checklist
from pal.execution.tool_registry import compile_tool_hint_signature
from pal.execution.native_search_rank import build_rank_manifest
from pal.execution.discovery_terms import DOMAIN_ALIASES


def build_table(declare, path):
    descriptors = {}

    def accept(desc, handler):
        if desc.alias in descriptors:
            raise ValueError(f"Duplicate alias {desc.alias}")
        descriptors[desc.alias] = desc

    session = declare(accept, path, lambda f: None)
    records = session.search_records
    entries = []
    for alias, desc in sorted(descriptors.items()):
        record = records[alias]
        item = {
            "is_parallel_safe": desc.is_parallel_safe, "lifecycle_access": desc.lifecycle_access,
            "alias": desc.alias, "canonical": desc.canonical, "mode": desc.mode,
            "description": desc.description, "summary": desc.summary or desc.description,
            "domain": desc.domain, "namespace": desc.namespace, "family": desc.family, "module_id": desc.module_id,
            "tags": list(desc.tags), "input_schema": desc.input_schema, "context_purpose": desc.context_purpose,
            "requires_approval": desc.requires_approval, "consent": desc.consent,
            "search_contract": {k: record[k] for k in ("use_when", "do_not_use_when", "input_contract", "execution", "tags") if k in record},
        }
        for flag in ("resident_management", "resident_recall", "resident_mutation", "inspect_registry", "echo_tag",
                     "output_schema", "provider_schema"):
            if value := getattr(desc, flag):
                item[flag] = value
        for target, when in desc.next_tool_hints:
            peer = descriptors.get(target)
            if peer:
                guide = compile_tool_hint_signature(target, when, peer.input_schema, direct=peer.mode == "direct")
                item.setdefault("next_tool_hints", []).append(
                    {"name": target, "signature": guide.signature, "use_when": guide.use_when})
        entries.append(item)
    return {
        "tools": entries,
        "developer_guides": [vars(guide) for guide in session.developer_guides],
        "search_rank": build_rank_manifest(1, records),
    }


def register_execution(accept, path, policy):
    tree = compile_provider_subtree(_NativeExecutionProvider(runtime=None), module_id="execution",
                                    lifecycle_scope=MODULE_TIER_CORE_FOUNDATION, detachable=False)
    registry = compile_registry_generation(generation_id=1, mounted_subtrees={"execution": tree})
    for alias in NATIVE_EXECUTION_ALIASES:
        indirect = alias == "inspect_execution_state"
        row = (registry.indirect_aliases if indirect else registry.direct_aliases)[alias]
        accept(replace(facet_descriptor(row, registry), inspect_registry=indirect), None)
    return FacetToolSession(search_records={name: registry.search_records[name] for name in NATIVE_EXECUTION_ALIASES})


def host_declarations():
    with TemporaryDirectory() as directory:
        path = Path(directory)
        return {"domain_aliases": dict(sorted(DOMAIN_ALIASES.items())),
                "management": build_table(register_native_tools, path),
                "checklist": build_table(register_checklist, path),
                "memory": build_table(register_memory, Path("/__pal_runtime__")),
                "memory_writes": build_table(register_mutations, path),
                "execution": build_table(register_execution, path)}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    path = Path(__file__).resolve().parents[1] / "python/pal/execution/native_core.json"
    payload = json.dumps(host_declarations(), indent=2, ensure_ascii=False) + "\n"
    if args.check:
        if path.read_text() != payload:
            raise SystemExit(f"stale declarations in {path}")
    else:
        path.write_text(payload)


if __name__ == "__main__":
    main()
