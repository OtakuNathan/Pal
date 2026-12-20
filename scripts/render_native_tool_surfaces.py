"""Freeze direct schemas without opening a runtime or starting a plugin service."""
from __future__ import annotations

import argparse
import json
from pathlib import Path

from pal.bunshin.workflow_capabilities import BunshinPublicProvider
from pal.checklist.capabilities import ChecklistIntrospectionProvider
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.emotion.runtime import EmotionRegistry, broadcast_provider
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.tool_registry import compile_registry_generation
from pal.execution.native_tools import NATIVE_EXECUTION_ALIASES, _NativeExecutionProvider
from pal.plugins_builtin.provider_surface import direct_surface
from pal.plugins_builtin.native_tool_support import facet_descriptor
from pal.proactive import ProactiveManager, ProactiveIntrospectionProvider
from pal.web_fetch.capabilities import WebFetchIntrospectionProvider
from pal.web_search.capabilities import WebSearchIntrospectionProvider


class _Declarations:
    def list_providers(self):
        return []


def surfaces():
    for declaration in (
        ChecklistIntrospectionProvider(service=_Declarations()),
        broadcast_provider(EmotionRegistry(None).broadcast),
        ProactiveIntrospectionProvider(ProactiveManager()),
        WebFetchIntrospectionProvider(service=_Declarations()),
        WebSearchIntrospectionProvider(service=_Declarations()),
        BunshinPublicProvider(runtime_root=Path(".")),
    ):
        name = "bunshin" if isinstance(declaration, BunshinPublicProvider) else declaration.module_id
        subtree = compile_provider_subtree(
            declaration, module_id=name, lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
        )
        registry = compile_registry_generation(generation_id=1, mounted_subtrees={name: subtree})
        rows = []
        for alias, record in sorted(registry.direct_aliases.items()):
            tool = facet_descriptor(record, registry)
            if tool.provider_schema is None:
                raise ValueError(f"missing direct presentation for {alias}")
            rows.append(dict(alias=alias, canonical=tool.canonical, description=tool.description, input_schema=tool.provider_schema))
        yield name, rows
    for name in ("artifact", "lsp", "skill"):
        yield name, []


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    base = Path(__file__).resolve().parents[1] / "python/pal/plugins_builtin"
    aliases = tuple(name for name in NATIVE_EXECUTION_ALIASES if name != "inspect_execution_state")
    local = direct_surface(_NativeExecutionProvider(runtime=_Declarations()), aliases)
    for name, rows in (*surfaces(), ("execution", local)):
        target = (base.parent if name == "execution" else base) / name / "native_direct.json"
        text = json.dumps(rows, indent=2, ensure_ascii=False) + "\n"
        if args.check:
            if not target.is_file() or target.read_text(encoding="utf-8") != text:
                raise SystemExit(f"Stale direct declarations for {name}")
        else:
            target.write_text(text, encoding="utf-8")


if __name__ == "__main__":
    main()
