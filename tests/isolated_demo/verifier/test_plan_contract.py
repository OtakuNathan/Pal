"""Verifier-owned checks of the scripted driver programs (contract level).

The module's entrypoint is driven by ``plan_for``/``continuation_plan``. Those plans
are the module's transcription of the accepted ``ScheduleRecord`` programs in
``contracts/pal_native_corpus.pyi``, so they are compiled and executed here against a
verifier-written transcription of the same contract, independent of the producer's
developer corpus.

Transient compile output goes under ``PAL_VERIFIER_BUILD_DIR`` when set, otherwise a
fresh temporary directory.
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
CORPUS_CONTRACT = PROJECT_DIR / "contracts" / "pal_native_corpus.pyi"


def _build_dir() -> Path:
    root = os.environ.get("PAL_VERIFIER_BUILD_DIR")
    path = Path(root) / "plan-contract" if root else Path(tempfile.mkdtemp(prefix="pal-plan-"))
    path.mkdir(parents=True, exist_ok=True)
    return path


@pytest.fixture(scope="module")
def plan_contract_binary() -> Path:
    compiler = shutil.which("g++") or shutil.which("c++")
    if compiler is None:
        pytest.skip("no C++ compiler is installed, so the plan contract cannot be built")
    build = _build_dir()
    binary = build / "plan_contract_test"
    command = [
        compiler,
        "-std=c++20",
        "-Wall",
        "-Wextra",
        f"-I{PROJECT_DIR / 'include'}",
        f"-I{PROJECT_DIR / 'demo'}",
        str(Path(__file__).resolve().parent / "plan_contract_test.cpp"),
        str(PROJECT_DIR / "demo" / "run_plan.cpp"),
        str(PROJECT_DIR / "demo" / "demo_input.cpp"),
        "-o",
        str(binary),
    ]
    built = subprocess.run(command, capture_output=True, text=True, timeout=300)
    assert built.returncode == 0, built.stdout + built.stderr
    assert "warning:" not in built.stderr, built.stderr
    return binary


def test_plan_programs_match_the_declared_contract(plan_contract_binary: Path) -> None:
    ran = subprocess.run([str(plan_contract_binary)], capture_output=True, text=True, timeout=120)
    assert ran.returncode == 0, ran.stdout + ran.stderr


def test_lease_race_hold_names_are_the_declared_corpus_literals() -> None:
    """The plan may only use hold names the verified corpus program declares."""
    contract = CORPUS_CONTRACT.read_text(encoding="utf-8")
    plan_source = (PROJECT_DIR / "demo" / "run_plan.cpp").read_text(encoding="utf-8")
    declared = ("quiescing:reset", "quiescing:shutdown")
    for name in declared:
        assert f"'{name}'" in contract, f"the corpus program never declares the hold {name!r}"
        assert f'"{name}"' in plan_source, f"the driver program does not use the declared hold {name!r}"
    # Two distinct holds are declared; a single hold cannot stand for both.
    assert "quiescing:" in contract
    assert plan_source.count('"quiescing:') == 2, (
        "the lease-race program must name exactly the two distinct declared holds"
    )
