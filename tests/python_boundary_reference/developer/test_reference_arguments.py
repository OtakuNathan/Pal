"""Focused developer tests for the reference oracle child contract."""
from __future__ import annotations

import hashlib
import sys
from pathlib import Path

import pytest

REFERENCE_DIR = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "reference"
if str(REFERENCE_DIR) not in sys.path:
    sys.path.insert(0, str(REFERENCE_DIR))

from reference_arguments import ReferenceInputError, parse_arguments  # noqa: E402


def _package(tmp_path: Path) -> tuple[Path, str]:
    package = tmp_path / "corpus.bin"
    package.write_bytes(b"verified package bytes")
    return package, hashlib.sha256(package.read_bytes()).hexdigest()


def _arguments(tmp_path: Path, **overrides: str) -> list[str]:
    package, digest = _package(tmp_path)
    values = {
        "script": "ordinary",
        "wire": "openai_completion",
        "package": str(package),
        "digest": digest,
        "root": str(tmp_path / "recovery"),
        "evidence": str(tmp_path / "evidence"),
        "capacity": "8",
    }
    values.update(overrides)
    return [
        values["script"],
        values["wire"],
        values["package"],
        values["digest"],
        values["root"],
        values["evidence"],
        values["capacity"],
    ]


def test_parses_exact_literal_arguments(tmp_path: Path) -> None:
    arguments = parse_arguments(_arguments(tmp_path))
    assert arguments.script == "ordinary"
    assert arguments.wire == "openai_completion"
    assert arguments.capacity == 8
    assert arguments.recovery_root.is_absolute()


def test_rejects_string_argv(tmp_path: Path) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments("ordinary openai_completion")  # type: ignore[arg-type]


def test_rejects_wrong_argument_count(tmp_path: Path) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments(_arguments(tmp_path)[:-1])


@pytest.mark.parametrize("script", ["Ordinary", "unknown", ""])
def test_rejects_unknown_replay(tmp_path: Path, script: str) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments(_arguments(tmp_path, script=script))


def test_rejects_unknown_wire(tmp_path: Path) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments(_arguments(tmp_path, wire="openai_response"))


@pytest.mark.parametrize("digest", ["A" * 64, "a" * 63, "g" * 64, ""])
def test_rejects_non_canonical_digest(tmp_path: Path, digest: str) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments(_arguments(tmp_path, digest=digest))


def test_rejects_relative_paths(tmp_path: Path) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments(_arguments(tmp_path, root="relative-root"))


def test_rejects_missing_package(tmp_path: Path) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments(_arguments(tmp_path, package=str(tmp_path / "absent.bin")))


def test_rejects_overlapping_roots(tmp_path: Path) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments(_arguments(tmp_path, root=str(tmp_path / "same"), evidence=str(tmp_path / "same")))


@pytest.mark.parametrize("capacity", ["0", "00", "-1", "+3", "1.0", "", " 4"])
def test_rejects_non_positive_capacity(tmp_path: Path, capacity: str) -> None:
    with pytest.raises(ReferenceInputError):
        parse_arguments(_arguments(tmp_path, capacity=capacity))
