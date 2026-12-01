"""Explicit conformance harness: run the existing HistoryRoot suite on C++ authority."""
from __future__ import annotations

import os
import sys
from importlib import import_module
from pathlib import Path


def pytest_configure(config):
    path = os.environ.get("PAL_NATIVE_LIVE_DIR")
    if not path:
        raise RuntimeError("native history conformance requires PAL_NATIVE_LIVE_DIR")
    sys.path.insert(0, str(Path(path).resolve()))
    module = import_module("_pal_native_resident")
    from pal.memory import history_root
    from pal.memory.history_owner import native_history_owner_factory
    history_root.PythonHistoryOwner = native_history_owner_factory(module)
