"""Build and run the isolated_demo developer test corpus.

The experiment is an opt-in standalone CMake/CTest project, so this test only wires the
repository harness to that project: it configures with the application target disabled
(the application needs the pinned dependency sources, which are an explicit input
blocker) and runs the developer CTest subset. It never touches the Pal runtime.
"""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[3]
PROJECT_DIR = REPO_ROOT / "experiments" / "native_core"


@pytest.mark.skipif(shutil.which("cmake") is None, reason="cmake is not installed")
def test_developer_corpus_builds_and_passes(tmp_path: Path) -> None:
    configure = [
        "cmake",
        "-S",
        str(PROJECT_DIR),
        "-B",
        str(tmp_path),
        "-DPAL_NATIVE_BUILD_APP=OFF",
        "-DPAL_NATIVE_BUILD_TESTS=ON",
    ]
    if shutil.which("ninja") is not None:
        configure += ["-G", "Ninja"]
    configured = subprocess.run(configure, capture_output=True, text=True, timeout=180)
    assert configured.returncode == 0, configured.stdout + configured.stderr

    built = subprocess.run(
        ["cmake", "--build", str(tmp_path)], capture_output=True, text=True, timeout=600
    )
    assert built.returncode == 0, built.stdout + built.stderr

    tested = subprocess.run(
        ["ctest", "--output-on-failure"], cwd=tmp_path, capture_output=True, text=True, timeout=600
    )
    assert tested.returncode == 0, tested.stdout + tested.stderr
