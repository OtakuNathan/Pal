"""Child entry diagnostics: verification before effects and no live fallback."""
from __future__ import annotations

import hashlib
import sys
from pathlib import Path

import pytest

REFERENCE_DIR = Path(__file__).resolve().parents[3] / "experiments" / "native_core" / "reference"
if str(REFERENCE_DIR) not in sys.path:
    sys.path.insert(0, str(REFERENCE_DIR))

import pal_native_reference as child  # noqa: E402


def _package(tmp_path: Path) -> tuple[Path, str]:
    package = tmp_path / "corpus.bin"
    package.write_bytes(b"immutable fixture package")
    return package, hashlib.sha256(package.read_bytes()).hexdigest()


def _argv(tmp_path: Path, package: Path, digest: str, *, script: str = "ordinary") -> list[str]:
    return [
        script,
        "openai_completion",
        str(package),
        digest,
        str(tmp_path / "recovery"),
        str(tmp_path / "evidence"),
        "4",
    ]


def test_verifies_package_digest(tmp_path: Path) -> None:
    package, digest = _package(tmp_path)
    child._verify_package(package, digest)
    with pytest.raises(child.ReferenceInputError):
        child._verify_package(package, "0" * 64)


def test_rejects_invalid_arguments_without_effects(tmp_path: Path, capsys) -> None:
    package, digest = _package(tmp_path)
    status = child.main(_argv(tmp_path, package, digest)[:-1])
    assert status == child.EXIT_INPUT_ERROR
    assert "pal-native-reference:" in capsys.readouterr().err


def test_rejects_digest_mismatch_before_opening_any_dependency(
    tmp_path: Path, monkeypatch, capsys
) -> None:
    package, _digest = _package(tmp_path)
    calls: list[str] = []

    def _dependency(name: str):
        calls.append(name)
        raise AssertionError("dependency must not be opened before package verification")

    monkeypatch.setattr(child, "load_dependency", _dependency)
    status = child.main(_argv(tmp_path, package, "f" * 64))
    assert status == child.EXIT_INPUT_ERROR
    assert calls == []
    assert "digest mismatch" in capsys.readouterr().err


def test_reports_a_missing_dependency_without_a_live_fallback(
    tmp_path: Path, monkeypatch, capsys
) -> None:
    # This fixture targets dependency lookup in the local checkout.
    monkeypatch.delenv("PAL_NATIVE_SINK_REFERENCE_ROOT", raising=False)
    package, digest = _package(tmp_path)

    def _dependency(name: str):
        raise child.ReferenceDependencyError(f"missing public dependency module {name!r}")

    monkeypatch.setattr(child, "load_dependency", _dependency)
    status = child.main(_argv(tmp_path, package, digest))
    assert status == child.EXIT_INPUT_ERROR
    assert "missing public dependency" in capsys.readouterr().err


def test_resume_requires_a_matching_restart_cut(tmp_path: Path) -> None:
    package, digest = _package(tmp_path)
    arguments = child.parse_arguments(_argv(tmp_path, package, digest, script="restart"))
    assert child._resume_from_cut(arguments) is False
    arguments.evidence_dir.mkdir()
    (arguments.evidence_dir / child.MARKER_NAME).write_text("0" * 64 + "\n", encoding="ascii")
    with pytest.raises(child.ReferenceInputError):
        child._resume_from_cut(arguments)
    (arguments.evidence_dir / child.MARKER_NAME).write_text(digest + "\n", encoding="ascii")
    assert child._resume_from_cut(arguments) is True


def test_marker_without_restart_script_is_rejected(tmp_path: Path) -> None:
    package, digest = _package(tmp_path)
    arguments = child.parse_arguments(_argv(tmp_path, package, digest))
    arguments.evidence_dir.mkdir()
    (arguments.evidence_dir / child.MARKER_NAME).write_text(digest + "\n", encoding="ascii")
    with pytest.raises(child.ReferenceInputError):
        child._resume_from_cut(arguments)

def test_cached_local_resident_cannot_claim_a_pinned_run(tmp_path, monkeypatch, capsys):
    from types import SimpleNamespace

    package, digest = _package(tmp_path)
    monkeypatch.setenv("PAL_NATIVE_SINK_REFERENCE_ROOT", str(tmp_path))
    monkeypatch.setattr(child, "select_legacy_source", lambda root: "verified-revision")
    monkeypatch.setattr(child, "load_dependency", lambda name: object())
    cached = SimpleNamespace(LEGACY_REVISION=None, ReferenceRunError=RuntimeError, ReferenceSession=object)
    monkeypatch.setitem(sys.modules, "reference_resident", cached)
    assert child.main(_argv(tmp_path, package, digest)) == child.EXIT_INPUT_ERROR
    diagnostic = capsys.readouterr().err
    assert "loaded with another source" in diagnostic
    assert "legacy reference revision" not in diagnostic
