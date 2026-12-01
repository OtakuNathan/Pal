"""Restart cut publication and the restored incarnation.

``python_edge.hpp``: the restart child atomically publishes
``evidence_dir/restart-ready.v1`` (the lowercase corpus SHA-256 plus LF) only
after both the durable round point and its evidence cut are recoverable, then
waits for driver termination; the next incarnation restores that closed
writer's point, issues no tool on startup and finishes its own evidence.
"""
from __future__ import annotations

import signal
import subprocess
import sys

from .conftest import (
    CHILD,
    CUT_NAME,
    WORKSPACE,
    child_arguments,
    child_environment,
    committed,
    parse_pairs,
    read_lane,
    run_child,
    wait_for_marker,
)


def test_restart_cut_is_published_after_the_round_point_and_resumes(tmp_path):
    package, digest = committed("restart", "openai_completion")
    recovery_root = tmp_path / "recovery"
    evidence_dir = tmp_path / "evidence"
    marker = evidence_dir / "restart-ready.v1"
    argv = [
        sys.executable,
        "-B",
        str(CHILD),
        *child_arguments(
            "restart", "openai_completion", package, digest, recovery_root, evidence_dir
        ),
    ]
    stdout_path = tmp_path / "child.stdout"
    stderr_path = tmp_path / "child.stderr"
    with open(stdout_path, "w", encoding="utf-8") as stdout, open(
        stderr_path, "w", encoding="utf-8"
    ) as stderr:
        child = subprocess.Popen(
            argv,
            cwd=str(WORKSPACE),
            env=child_environment(),
            stdin=subprocess.DEVNULL,
            stdout=stdout,
            stderr=stderr,
            text=True,
        )
        try:
            wait_for_marker(marker, child)

            assert marker.read_bytes() == digest.encode("ascii") + b"\n"
            cut = evidence_dir / "inc-000001" / CUT_NAME
            assert cut.exists(), "the sealed evidence cut must exist before readiness"
            cut_counts = parse_pairs(cut.read_text(encoding="utf-8"), "restart cut")
            assert child.poll() is None, "the first incarnation must wait for its driver"

            sealed_marks = [
                record[3]
                for record in read_lane(evidence_dir, "resident", 1)[
                    : int(cut_counts["cut.resident"])
                ]
            ]
            assert "point_saved" in sealed_marks, (
                "readiness was published before the durable round point"
            )

            child.send_signal(signal.SIGTERM)
            assert child.wait(timeout=120) == 0, stderr_path.read_text(encoding="utf-8")
        finally:
            if child.poll() is None:
                child.kill()
                child.wait(timeout=60)

    assert marker.exists(), "the sealed cut must survive supervised termination"
    assert [record[3] for record in read_lane(evidence_dir, "tool", 1)] == [
        "issue",
        "result",
        "issue",
        "result",
    ]
    assert read_lane(evidence_dir, "outbox", 1) == [], "the cut precedes the terminal reply"
    assert len(read_lane(evidence_dir, "provider", 1)) == 1

    second = run_child(
        "restart",
        "openai_completion",
        tmp_path,
        package=package,
        digest=digest,
        recovery_root=recovery_root,
        evidence_dir=evidence_dir,
        timeout=300.0,
    )
    assert second.returncode == 0, second.stderr
    assert second.complete
    assert second.header["incarnations"] == "2"

    assert second.lanes("tool", incarnation=2) == [], (
        "the restored incarnation must not issue a tool on startup"
    )
    for lane in ("resident", "provider", "tool", "outbox", "delivery"):
        assert second.lanes(lane, incarnation=2) == [], (
            f"the restore-only incarnation must carry no {lane} row"
        )
    history = second.lanes("history", incarnation=2)
    assert [record[3] for record in history] == ["restore"], history
    assert history[0][4], "restored canonical L1 turns must be recorded"


