"""Input rejection of the literal child entrypoint.

``pal_native_reference.pyi::main`` requires that invalid or unsafe input is
rejected with a diagnostic and a nonzero status, and the package is verified
before any effect. These checks use the committed package as the valid
counterpart so a rejection is attributable to the one invalid field.
"""
from __future__ import annotations

import shutil

import pytest

from .conftest import (
    DIAGNOSTIC_PREFIX,
    EXIT_INPUT_ERROR,
    committed,
    run_child,
)


def test_corrupt_package_digest_is_refused_before_any_effect(tmp_path):
    package, _digest = committed("ordinary", "openai_completion")
    run = run_child("ordinary", "openai_completion", tmp_path, package=package, digest="0" * 64)
    assert run.returncode == EXIT_INPUT_ERROR, run.stderr
    assert DIAGNOSTIC_PREFIX in run.stderr
    assert "digest mismatch" in run.stderr
    assert not run.evidence_dir.exists()
    assert not run.recovery_root.exists()


@pytest.mark.parametrize(
    ("script", "wire", "capacity", "fragment"),
    [
        ("ordinary_image", "openai_completion", 4, "unknown replay script"),
        ("ordinary", "openai_response", 4, "unknown wire shape"),
        ("ordinary", "openai_completion", 0, "capacity"),
        ("ordinary", "openai_completion", -1, "capacity"),
    ],
)
def test_invalid_selection_is_refused(tmp_path, script, wire, capacity, fragment):
    package, digest = committed("ordinary", "openai_completion")
    run = run_child(
        script, wire, tmp_path, package=package, digest=digest, capacity=capacity
    )
    assert run.returncode == EXIT_INPUT_ERROR, run.stderr
    assert DIAGNOSTIC_PREFIX in run.stderr
    assert fragment in run.stderr
    assert not run.evidence_dir.exists()


def test_package_inside_the_run_roots_is_refused(tmp_path):
    package, digest = committed("ordinary", "openai_completion")
    evidence = tmp_path / "evidence"
    evidence.mkdir()
    copied = evidence / package.name
    shutil.copyfile(package, copied)
    run = run_child(
        "ordinary",
        "openai_completion",
        tmp_path,
        package=copied,
        digest=digest,
        evidence_dir=evidence,
    )
    assert run.returncode == EXIT_INPUT_ERROR, run.stderr
    assert "outside this run's roots" in run.stderr
    assert not (evidence / "inc-000001").exists()


def test_restart_marker_must_match_the_verified_digest(tmp_path):
    package, digest = committed("restart", "openai_completion")
    evidence = tmp_path / "evidence"
    evidence.mkdir()
    (evidence / "restart-ready.v1").write_text("f" * 64 + "\n", encoding="ascii")
    run = run_child(
        "restart",
        "openai_completion",
        tmp_path,
        package=package,
        digest=digest,
        evidence_dir=evidence,
    )
    assert run.returncode == EXIT_INPUT_ERROR, run.stderr
    assert "restart marker does not match" in run.stderr
    assert not (evidence / "inc-000001").exists()


def test_marker_without_the_restart_selection_is_refused(tmp_path):
    package, digest = committed("ordinary", "openai_completion")
    evidence = tmp_path / "evidence"
    evidence.mkdir()
    (evidence / "restart-ready.v1").write_text(digest + "\n", encoding="ascii")
    run = run_child(
        "ordinary",
        "openai_completion",
        tmp_path,
        package=package,
        digest=digest,
        evidence_dir=evidence,
    )
    assert run.returncode == EXIT_INPUT_ERROR, run.stderr
    assert "not the restart replay" in run.stderr
    assert not (evidence / "inc-000001").exists()
