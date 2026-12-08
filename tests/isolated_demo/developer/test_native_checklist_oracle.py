"""Native passive checklist value/restore semantics against the pinned legacy owner."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys

import pytest


def test_native_checklist_matches_independent_legacy():
    legacy = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not legacy or not build:
        pytest.skip("independent legacy checkout and native build not supplied")
    legacy, build = Path(legacy).resolve(), Path(build).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == (
        "278746586f47da59a16db6e36b60e8378a3792bf"
    )
    script = """
import json
from dataclasses import asdict
from pathlib import Path
import pal
from pal.checklist.service import ChecklistService
from pal.checklist.runtime_state import ChecklistRuntimeStatePort
assert Path(pal.__file__).resolve().is_relative_to(Path.cwd() / "src")
owner=ChecklistService()
out=[None]
out.append(asdict(owner.upsert([{"step":"　第一项 ","status":"pending"},{"step":"second","status":"in_progress"}])))
out.append(asdict(owner.check(" 第一项 ").snapshot))
for plan in ([{"step":" duplicate "},{"step":"duplicate"}], [{"step":"valid","status":" "}]):
    try:
        owner.upsert(plan)
    except ValueError:
        pass
    else:
        raise AssertionError("invalid legacy mutation accepted")
port=ChecklistRuntimeStatePort(owner)
payload=port.snapshot_state()
restored=ChecklistService()
restored_port=ChecklistRuntimeStatePort(restored)
restored_port.install_prepared_state(restored_port.prepare_restore_state(payload))
assert owner.show()==restored.show()
out.append(asdict(restored.check("second").snapshot))
out.append(restored.show())
out.append(asdict(restored.upsert([{"step":"ready","status":"completed"}])))
out.append(restored.show())
print(json.dumps(out,ensure_ascii=False))
"""
    result = subprocess.run([sys.executable, "-c", script], cwd=legacy, text=True,
                            capture_output=True, timeout=20,
                            env={**os.environ, "PYTHONPATH": f"{legacy / 'src'}:{legacy}", "PYTHONNOUSERSITE": "1"})
    assert result.returncode == 0, result.stderr
    driver = build / "native_memory_checkpoint_driver"
    assert driver.is_file()
    native = subprocess.run([str(driver), "--checklist"], capture_output=True, text=True, timeout=20)
    assert native.returncode == 0, native.stderr
    assert json.loads(native.stdout) == json.loads(result.stdout)
