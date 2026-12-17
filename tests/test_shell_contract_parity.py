"""The built-in run_shell declaration matches the optional pal-shell-native contract."""
from __future__ import annotations

import json
from dataclasses import replace
from pathlib import Path

import pytest

from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.native_tools import _NativeExecutionProvider
from pal.execution.tool_presentation import compact_input_contract
from pal.execution.tool_registry import compile_registry_generation
from pal.plugins_builtin.native_tool_support import facet_descriptor


def _blob(value) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def _generation(provider):
    subtree = compile_provider_subtree(provider, module_id="execution",
                                       lifecycle_scope=MODULE_TIER_CORE_FOUNDATION, detachable=False)
    return compile_registry_generation(generation_id=1, mounted_subtrees={"execution": subtree})


def _record(generation, alias: str):
    return generation.direct_aliases.get(alias) or generation.indirect_aliases.get(alias)


def _model_definition(record, generation) -> bytes:
    descriptor = facet_descriptor(record, generation)
    # These are the fields the native host includes in the tool signature.
    return json.dumps(
        {"name": descriptor.alias, "description": descriptor.description,
         "input_schema": descriptor.provider_schema}, ensure_ascii=False, separators=(",", ":"),
    ).encode()


def test_run_shell_native_definition_excludes_optional_tool_hints():
    generation = _generation(object.__new__(_NativeExecutionProvider))
    shell = _record(generation, "run_shell")
    with_hints = replace(shell, compiled_description=(
        shell.surface_description + "\nPossible next tools:\n- `read_shell_session` (direct) — Inspect output."
    ))
    assert _model_definition(shell, generation) == _model_definition(with_hints, generation)
    assert b"Possible next tools:" not in _model_definition(shell, generation)


def test_builtin_file_and_shell_contracts_match_installed_shell_host():
    capabilities = pytest.importorskip("pal_shell_native.capabilities")

    class DummyShell:
        pass

    class DummyRuntime:
        runtime_root = Path("/tmp")
        shell_owner = DummyShell()

    core = _generation(object.__new__(_NativeExecutionProvider))
    host = _generation(capabilities.NativeExecutionProvider(runtime=DummyRuntime()))
    for alias in ("read_file", "edit_file", "write_file", "run_shell"):
        core_record = _record(core, alias)
        host_record = _record(host, alias)
        assert core_record is not None and host_record is not None, alias
        assert _blob(compact_input_contract(core_record.input_schema)) == _blob(
            compact_input_contract(host_record.input_schema)), alias
        assert _blob(core.provider_specs.get(alias)) == _blob(host.provider_specs.get(alias)), alias
        assert core_record.execution == host_record.execution, alias
        assert core_record.surface_description == host_record.surface_description, alias
        assert core_record.guidance.purpose == host_record.guidance.purpose, alias
        assert core_record.guidance.use_when == host_record.guidance.use_when, alias
        assert core_record.guidance.do_not_use_when == host_record.guidance.do_not_use_when, alias
        assert core_record.guidance.failure_next_steps == host_record.guidance.failure_next_steps, alias
        assert core_record.canonical_path == host_record.canonical_path, alias
        assert _model_definition(core_record, core) == _model_definition(host_record, host), alias
