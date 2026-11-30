"""Independent verifier harness for the production-Python reference oracle child.

Every case drives the delivered entrypoint as a literal program
(``experiments/native_core/reference/pal_native_reference.py`` with the seven
argv values ``python_edge.hpp::reference_launch`` promises) against the
committed content-addressed corpus packages and the real
``pal_native_corpus``/``pal_native_evidence`` modules.

Run evidence is read back from the run's ``evidence_dir`` through the v1
record encoding owned by ``python_boundary_evidence`` (``_evidence_format``),
including the per-record CRC, so a truncated or corrupted artifact is a failure
instead of a shorter comparable stream.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import time
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import pytest

WORKSPACE = Path(__file__).resolve().parents[3]
REFERENCE = WORKSPACE / "experiments" / "native_core" / "reference"
CORPUS = WORKSPACE / "experiments" / "native_core" / "corpus"
EVIDENCE = WORKSPACE / "experiments" / "native_core" / "evidence"
PACKAGES = CORPUS / "packages"
CHILD = REFERENCE / "pal_native_reference.py"

for _path in (REFERENCE, CORPUS, EVIDENCE):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

from _evidence_format import (  # noqa: E402
    ABORT_NAME,
    COMPLETE_KEY,
    CUT_NAME,
    HEADER_NAME,
    INCARNATIONS_KEY,
    LANES,
    incarnation_dir_name,
    lane_file_name,
    parse_pairs,
)

DIAGNOSTIC_PREFIX = "pal-native-reference:"
EXIT_INPUT_ERROR = 2


def committed(script: str, wire: str) -> tuple[Path, str]:
    """The single committed package for one verified selection."""
    matches = sorted(PACKAGES.glob(f"{script}.{wire}.*.palcorpus"))
    assert len(matches) == 1, f"expected one committed package for {script}/{wire}: {matches}"
    package = matches[0]
    return package, package.name.split(".")[2]


def committed_tool_call_ids(script: str, wire: str) -> list[str]:
    """The exact accepted provider call ids the committed fixture declares."""
    import pal_native_corpus

    package, digest = committed(script, wire)
    view = pal_native_corpus.open_fixture(package, script, wire, digest)
    try:
        return [str(record["call_id"]) for record in view.records("tool_responses")]
    finally:
        view.close()


def child_environment() -> dict[str, str]:
    """PYTHONPATH the corpus README declares for Python consumers."""
    environment = dict(os.environ)
    parts = [str(CORPUS), str(EVIDENCE)]
    existing = environment.get("PYTHONPATH")
    if existing:
        parts.append(existing)
    environment["PYTHONPATH"] = os.pathsep.join(parts)
    return environment


def child_arguments(
    script: str,
    wire: str,
    package: Path,
    digest: str,
    recovery_root: Path,
    evidence_dir: Path,
    capacity: int = 4,
) -> list[str]:
    return [
        script,
        wire,
        str(package),
        digest,
        str(recovery_root),
        str(evidence_dir),
        str(capacity),
    ]


@dataclass
class ChildRun:
    """One spawned child invocation plus the run it belongs to."""

    script: str
    wire: str
    package: Path
    digest: str
    recovery_root: Path
    evidence_dir: Path
    returncode: int
    stdout: str
    stderr: str

    @property
    def header(self) -> dict[str, str]:
        path = self.evidence_dir / HEADER_NAME
        if not path.exists():
            return {}
        return parse_pairs(path.read_text(encoding="utf-8"), "evidence header")

    @property
    def complete(self) -> bool:
        return self.header.get(COMPLETE_KEY) == "true"

    @property
    def aborted(self) -> bool:
        return (self.evidence_dir / ABORT_NAME).exists()

    @property
    def marker(self) -> Path:
        return self.evidence_dir / "restart-ready.v1"

    def lanes(self, lane: str, incarnation: int = 1) -> list[Any]:
        return read_lane(self.evidence_dir, lane, incarnation)

    def sealed_cut(self, incarnation: int = 1) -> Path:
        return self.evidence_dir / incarnation_dir_name(incarnation) / CUT_NAME


def parse_record(raw: bytes) -> tuple[str, int, int, list[str], Any]:
    """Decode one v1 record line, verifying its length and CRC."""
    body, _, checksum = raw.rpartition(b" ")
    prefix, lane, incarnation, ordinal, causes, length, payload = body.split(b" ", 6)
    assert prefix == b"R1", f"not a v1 record: {raw[:24]!r}"
    assert len(payload) == int(length), f"record length mismatch: {raw[:48]!r}"
    actual = format(zlib.crc32(body) & 0xFFFFFFFF, "08x")
    assert checksum.decode() == actual, f"record CRC mismatch: {raw[:48]!r}"
    links = [] if causes == b"-" else causes.decode().split(",")
    return lane.decode(), int(incarnation), int(ordinal), links, json.loads(payload)


def read_lane(evidence_dir: Path, lane: str, incarnation: int = 1) -> list[Any]:
    path = evidence_dir / incarnation_dir_name(incarnation) / lane_file_name(lane)
    if not path.exists():
        return []
    records: list[Any] = []
    for raw in path.read_bytes().split(b"\n"):
        if not raw:
            continue
        parsed_lane, parsed_incarnation, ordinal, _links, payload = parse_record(raw)
        assert parsed_lane == lane and parsed_incarnation == incarnation
        assert ordinal == len(records) + 1, "lane ordinals must be consecutive from one"
        records.append(payload)
    return records


def read_lanes(evidence_dir: Path, incarnation: int = 1) -> dict[str, list[Any]]:
    return {lane: read_lane(evidence_dir, lane, incarnation) for lane in LANES}


def run_child(
    script: str,
    wire: str,
    tmp_path: Path,
    *,
    package: Path | None = None,
    digest: str | None = None,
    capacity: int = 4,
    timeout: float = 240.0,
    recovery_root: Path | None = None,
    evidence_dir: Path | None = None,
) -> ChildRun:
    """Spawn the literal child entrypoint and wait for it."""
    if package is None:
        package, committed_digest = committed(script, wire)
        digest = committed_digest if digest is None else digest
    assert digest is not None
    root = recovery_root or (tmp_path / "recovery")
    evidence = evidence_dir or (tmp_path / "evidence")
    argv = [sys.executable, "-B", str(CHILD), *child_arguments(
        script, wire, package, digest, root, evidence, capacity
    )]
    completed = subprocess.run(
        argv,
        cwd=str(WORKSPACE),
        env=child_environment(),
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    return ChildRun(
        script=script,
        wire=wire,
        package=package,
        digest=digest,
        recovery_root=root,
        evidence_dir=evidence,
        returncode=completed.returncode,
        stdout=completed.stdout,
        stderr=completed.stderr,
    )


def marks(run: ChildRun, incarnation: int = 1) -> list[Any]:
    return [record[3] for record in run.lanes("resident", incarnation)]


def stages(run: ChildRun, lane: str, incarnation: int = 1) -> list[Any]:
    return [record[3] for record in run.lanes(lane, incarnation)]


def wait_for_marker(marker: Path, process: subprocess.Popen[str], timeout: float = 180.0) -> None:
    """Wait for the restart cut, failing fast if the child dies first."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if marker.exists():
            return
        if process.poll() is not None:
            _stdout, stderr = process.communicate()
            pytest.fail(
                "the child exited before publishing restart-ready.v1: "
                f"status={process.returncode}\n{stderr}"
            )
        time.sleep(0.1)
    pytest.fail(f"restart-ready.v1 was not published within {timeout:.0f}s")
