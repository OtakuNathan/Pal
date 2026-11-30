"""Restart readiness marker: content, atomicity and refusal of bad digests."""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

REFERENCE_DIR = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "reference"
if str(REFERENCE_DIR) not in sys.path:
    sys.path.insert(0, str(REFERENCE_DIR))

from reference_restart import MARKER_NAME, RestartMarkerError, publish_restart_ready  # noqa: E402


def test_publishes_lowercase_digest_plus_lf(tmp_path: Path) -> None:
    digest = "0123456789abcdef" * 4
    marker = publish_restart_ready(tmp_path, digest)
    assert marker == tmp_path / MARKER_NAME
    assert marker.read_bytes() == digest.encode("ascii") + b"\n"
    assert marker.read_text(encoding="ascii") == digest + "\n"


def test_replaces_a_previous_marker_atomically(tmp_path: Path) -> None:
    first = "a" * 64
    second = "b" * 64
    publish_restart_ready(tmp_path, first)
    publish_restart_ready(tmp_path, second)
    assert (tmp_path / MARKER_NAME).read_text(encoding="ascii") == second + "\n"
    assert not [item for item in tmp_path.iterdir() if item.name.startswith(".")]


@pytest.mark.parametrize("digest", ["A" * 64, "a" * 63, "z" * 64, ""])
def test_refuses_non_canonical_digest(tmp_path: Path, digest: str) -> None:
    with pytest.raises(RestartMarkerError):
        publish_restart_ready(tmp_path, digest)


def test_refuses_a_missing_evidence_directory(tmp_path: Path) -> None:
    with pytest.raises(RestartMarkerError):
        publish_restart_ready(tmp_path / "absent", "c" * 64)
