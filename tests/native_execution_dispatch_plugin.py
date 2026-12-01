"""Run existing Execution conformance with the selected native route compiler."""
from __future__ import annotations

from importlib import import_module
import os
from pathlib import Path
import sys


def pytest_configure(config):
    path = os.environ.get("PAL_NATIVE_LIVE_DIR")
    if not path:
        raise RuntimeError("native execution conformance requires PAL_NATIVE_LIVE_DIR")
    sys.path.insert(0, str(Path(path).resolve()))
    module = import_module("_pal_native_resident")
    from pal.execution import runtime
    from pal.execution.native_dispatch import native_dispatch_factory
    runtime.PythonDispatch = native_dispatch_factory(module)
