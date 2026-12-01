"""Explicit existing-suite conformance with native cut and physical payload owners."""
from __future__ import annotations

import os
import sys
from importlib import import_module
from pathlib import Path


def pytest_configure(config):
    path = os.environ.get("PAL_NATIVE_LIVE_DIR")
    if not path:
        raise RuntimeError("native payload conformance requires PAL_NATIVE_LIVE_DIR")
    sys.path.insert(0, str(Path(path).resolve()))
    module = import_module("_pal_native_resident")
    from pal.memory import history_root, turn_ir
    from pal.memory.history_owner import native_history_owner_factory
    from pal.memory.native_turn_storage import native_turn_table_factory
    history_root.PythonHistoryOwner = native_history_owner_factory(module)
    turn_ir.PythonTurnTable = native_turn_table_factory(module)
