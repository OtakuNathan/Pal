"""Build-time projection of replaceable direct tools. Never import a candidate in the resident."""
from __future__ import annotations

from collections.abc import Iterable
from typing import Any

from jsonschema import Draft202012Validator

from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.tool_registry import compile_registry_generation
from pal.plugins_builtin.native_tool_support import facet_descriptor


def direct_surface(provider: Any, aliases: Iterable[str]) -> list[dict[str, Any]]:
    tree = compile_provider_subtree(provider, module_id="execution",
                                    lifecycle_scope=MODULE_TIER_CORE_FOUNDATION, detachable=False)
    registry = compile_registry_generation(generation_id=1, mounted_subtrees={"execution": tree})
    result = []
    for alias in aliases:
        record = registry.direct_aliases[alias]
        desc = facet_descriptor(record, registry)
        schema = desc.provider_schema
        if not desc.description.strip() or not desc.canonical or not schema or schema.get("type") != "object":
            raise ValueError(f"{alias}: incomplete direct declaration")
        Draft202012Validator.check_schema(schema)
        if set(schema.get("required", ())) - schema.get("properties", {}).keys():
            raise ValueError(f"{alias}: undeclared required argument")
        result.append(dict(alias=alias, canonical=desc.canonical, description=desc.description, input_schema=schema))
    if not result or len({row["alias"] for row in result}) != len(result):
        raise ValueError("empty or duplicate direct tool selection")
    return result
