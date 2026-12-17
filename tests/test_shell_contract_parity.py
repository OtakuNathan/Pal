"""The built-in run_shell declaration matches the optional pal-shell-native contract."""
from __future__ import annotations

import json
from pathlib import Path

import pytest

from pal.core.module_registry import MODULE_TIER_CORE_FOUNDATION
from pal.execution.capability_compiler import compile_provider_subtree
from pal.execution.native_tools import _NativeExecutionProvider
from pal.execution.tool_presentation import compact_input_contract
from pal.execution.tool_registry import compile_registry_generation


def _blob(value) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def _generation(provider):
    subtree = compile_provider_subtree(provider, module_id="execution",
                                       lifecycle_scope=MODULE_TIER_CORE_FOUNDATION, detachable=False)
    return compile_registry_generation(generation_id=1, mounted_subtrees={"execution": subtree})


def _record(generation, alias: str):
    return generation.direct_aliases.get(alias) or generation.indirect_aliases.get(alias)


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
        if alias != "run_shell":
            assert core_record.compiled_description == host_record.compiled_description, alias
    # The shell host appends its on-demand next-tool hints; the shared description prefix is identical.
    core_shell = _record(core, "run_shell")
    host_shell = _record(host, "run_shell")
    assert host_shell.compiled_description.startswith(core_shell.compiled_description)
    assert host_shell.compiled_description[len(core_shell.compiled_description):].startswith("\nPossible next tools:")
