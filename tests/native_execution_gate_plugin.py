"""Select the native gate/dispatch for existing Execution conformance runtimes."""
from __future__ import annotations

from importlib import import_module
import os
from pathlib import Path
import sys

import pytest


def pytest_configure(config):
    path = os.environ.get("PAL_NATIVE_LIVE_DIR")
    if not path:
        raise RuntimeError("native gate conformance requires PAL_NATIVE_LIVE_DIR")
    sys.path.insert(0, str(Path(path).resolve()))


@pytest.fixture(autouse=True)
def native_gate_runtime_selection(monkeypatch):
    native = import_module("_pal_native_resident")
    from pal.execution.runtime import ExecutionRuntime
    from pal.execution.native_dispatch import native_dispatch_factory
    from pal.execution.native_result_rules import native_result_rules
    from pal.execution.result_rules import PYTHON_RESULT_RULES
    from pal.foundation.lifecycle_gate import WriterPreferredRWGate
    from pal.foundation.native_lifecycle_gate import native_lifecycle_gate

    original = ExecutionRuntime.__post_init__
    dispatch = native_dispatch_factory(native)
    from pal.execution.native_catalog import native_catalog_factory
    snapshots = os.environ.get("PAL_TEST_NATIVE_SNAPSHOT") == "1"
    logical = snapshots or os.environ.get("PAL_TEST_NATIVE_LOGICAL") == "1"
    ranking = logical or os.environ.get("PAL_TEST_NATIVE_RANK") == "1"
    catalog = native_catalog_factory(native, rank=ranking) if ranking or os.environ.get("PAL_TEST_NATIVE_CATALOG") == "1" else None
    output = catalog is not None or os.environ.get("PAL_TEST_NATIVE_OUTPUT") == "1"
    result = native_result_rules(native, output=output) if output or os.environ.get("PAL_TEST_NATIVE_RESULT") == "1" else None
    owned = []

    def initialize(runtime):
        if isinstance(runtime.lifecycle_gate, WriterPreferredRWGate):
            workers = result is not None or os.environ.get("PAL_TEST_NATIVE_WORKER") == "1"
            runtime.lifecycle_gate = native_lifecycle_gate(
                native, capacity=64, registry=workers or os.environ.get("PAL_TEST_NATIVE_REGISTRY") == "1", workers=workers,
            )
            owned.append(runtime.lifecycle_gate)
        if runtime.dispatch_factory is None:
            runtime.dispatch_factory = dispatch
        if catalog is not None and runtime.catalog_factory is None:
            runtime.catalog_factory = catalog
        if result is not None and runtime.result_rules is PYTHON_RESULT_RULES:
            runtime.result_rules = result
        if logical:
            from pal.execution.session_state import InMemoryLogicalExecutionState
            from pal.execution.native_logical_state import native_logical_state
            from pal.foundation.native_lifecycle_gate import NativeLifecycleGate
            if type(runtime.logical_state) is InMemoryLogicalExecutionState and isinstance(runtime.lifecycle_gate, NativeLifecycleGate):
                runtime.logical_state = native_logical_state(native, runtime.lifecycle_gate)
        if snapshots and runtime.result_snapshots is None:
            from pal.execution.native_result_snapshots import native_snapshot_factory
            from pal.foundation.native_lifecycle_gate import NativeLifecycleGate
            if isinstance(runtime.lifecycle_gate, NativeLifecycleGate):
                runtime.snapshot_store_factory = native_snapshot_factory(native, runtime.lifecycle_gate)
        original(runtime)

    monkeypatch.setattr(ExecutionRuntime, "__post_init__", initialize)
    yield
    for gate in reversed(owned):
        gate.close()
