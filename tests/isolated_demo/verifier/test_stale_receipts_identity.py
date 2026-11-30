"""Verifier-owned checks of the stale task-receipt rendezvous helper.

fenced_admission requires stale receipts to be identified by the whole lease identity,
including against a successor that reuses a turn ID. The driver's rendezvous with the
duplicate task receipt relies on that comparison, so the rule is checked here against
the module's own helper, independent of the developer corpus.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[3]
PROJECT_DIR = REPO_ROOT / "experiments" / "native_core"


def test_stale_receipt_identity_and_stimulus_boundary() -> None:
    compiler = shutil.which("g++") or shutil.which("c++")
    if compiler is None:
        pytest.skip("no C++ compiler is installed, so the receipt identity rule cannot be built")
    root = os.environ.get("PAL_VERIFIER_BUILD_DIR")
    build = Path(root) / "stale-receipts" if root else Path(tempfile.mkdtemp(prefix="pal-receipts-"))
    build.mkdir(parents=True, exist_ok=True)
    binary = build / "stale_receipts_identity_test"
    built = subprocess.run(
        [
            compiler,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            f"-I{PROJECT_DIR / 'include'}",
            f"-I{PROJECT_DIR / 'demo'}",
            str(Path(__file__).resolve().parent / "stale_receipts_identity_test.cpp"),
            str(PROJECT_DIR / "demo" / "stale_receipts.cpp"),
            "-o",
            str(binary),
        ],
        capture_output=True,
        text=True,
        timeout=300,
    )
    assert built.returncode == 0, built.stdout + built.stderr
    assert "warning:" not in built.stderr, built.stderr
    ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120)
    assert ran.returncode == 0, ran.stdout + ran.stderr
