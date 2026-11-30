"""Sink end-to-end cases for the delivered ``pal-native-demo`` entrypoint.

Every bound system scenario is declared through one of these command lines, so this
suite drives the real executable (not an internal library) once the pinned local
Flux Foundry / Jacquard / Portal builds and the Pal Python environment are supplied:

    PAL_RUN_NATIVE_SINK=1
    PAL_NATIVE_FF_INCLUDE_DIR / PAL_NATIVE_FF_LIBRARY
    PAL_NATIVE_JACQUARD_INCLUDE_DIR / PAL_NATIVE_JACQUARD_LIBRARY
    PAL_NATIVE_PORTAL_INCLUDE_DIR / PAL_NATIVE_PORTAL_LIBRARY
    PAL_NATIVE_PYTHON_EXECUTABLE

Without those inputs the cases skip instead of substituting a fixture: a missing pin
is an input blocker for this experiment, never permission to fake the consumer.
"""

from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[3]
PROJECT_DIR = REPO_ROOT / "experiments" / "native_core"

PIN_VARIABLES = (
    "PAL_NATIVE_FF_INCLUDE_DIR",
    "PAL_NATIVE_FF_LIBRARY",
    "PAL_NATIVE_JACQUARD_INCLUDE_DIR",
    "PAL_NATIVE_JACQUARD_LIBRARY",
    "PAL_NATIVE_PORTAL_INCLUDE_DIR",
    "PAL_NATIVE_PORTAL_LIBRARY",
    "PAL_NATIVE_PYTHON_EXECUTABLE",
)

# One run per declared entrypoint: differential ordinary per wire, the two lease
# races, the two interrupt boundaries, restart, the four adverse scripts, measure.
SCENARIOS = (
    ("differential", "ordinary", "openai_completion"),
    ("differential", "ordinary", "anthropic_messages"),
    ("differential", "priority_and_barriers", "openai_completion"),
    ("differential", "stale_teardown", "openai_completion"),
    ("differential", "stop_before_accept", "openai_completion"),
    ("differential", "stop_after_accept", "openai_completion"),
    ("differential", "restart", "openai_completion"),
    ("differential", "revoked_tool", "openai_completion"),
    ("differential", "outbox_rejection", "openai_completion"),
    ("differential", "remote_failure", "openai_completion"),
    ("differential", "transport_loss", "openai_completion"),
    ("measure", "long_history", "openai_completion"),
    ("measure", "long_history", "anthropic_messages"),
)


def _missing_inputs() -> list[str]:
    if os.environ.get("PAL_RUN_NATIVE_SINK") != "1":
        return ["PAL_RUN_NATIVE_SINK=1"]
    missing = [name for name in PIN_VARIABLES if not os.environ.get(name)]
    return missing or [name for name in ("cmake",) if shutil.which(name) is None]


@pytest.fixture(scope="session")
def native_demo() -> Path:
    missing = _missing_inputs()
    if missing:
        pytest.skip(f"pinned sink inputs are not available: {missing}")
    build_root = Path(os.environ.get("PAL_VERIFIER_BUILD_DIR", "/tmp")) / "native-sink"
    configure = [
        "cmake",
        "-S",
        str(PROJECT_DIR),
        "-B",
        str(build_root),
        "-DPAL_NATIVE_BUILD_APP=ON",
        "-DPAL_NATIVE_BUILD_TESTS=OFF",
    ]
    configure += [f"-D{name}={os.environ[name]}" for name in PIN_VARIABLES]
    if shutil.which("ninja") is not None:
        configure += ["-G", "Ninja"]
    configured = subprocess.run(configure, capture_output=True, text=True, timeout=600)
    assert configured.returncode == 0, configured.stdout + configured.stderr
    built = subprocess.run(
        ["cmake", "--build", str(build_root), "--target", "pal-native-demo", "-j", "4"],
        capture_output=True,
        text=True,
        timeout=3600,
    )
    assert built.returncode == 0, built.stdout + built.stderr
    executable = build_root / "pal-native-demo"
    assert executable.is_file(), built.stdout + built.stderr
    return executable


@pytest.mark.parametrize(("mode", "script", "wire"), SCENARIOS)
def test_scenario_reaches_a_matched_differential(
    native_demo: Path, mode: str, script: str, wire: str
) -> None:
    ran = subprocess.run(
        [str(native_demo), mode, script, wire],
        capture_output=True,
        text=True,
        timeout=1800,
    )
    output = ran.stdout + ran.stderr
    assert ran.returncode == 0, output
    assert "MATCH" in ran.stdout, output
    assert "difference:" not in ran.stdout, output


def test_illegal_input_is_rejected_before_any_state(native_demo: Path) -> None:
    rejected = subprocess.run(
        [str(native_demo), "differential", "long_history", "openai_completion"],
        capture_output=True,
        text=True,
        timeout=120,
    )
    assert rejected.returncode == 2, rejected.stdout + rejected.stderr
    assert "usage:" in rejected.stderr, rejected.stderr
