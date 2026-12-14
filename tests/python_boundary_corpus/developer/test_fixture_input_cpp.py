"""Focused checks for the corpus C++ surface: select_fixture and fixture_input.

The probe is compiled from this directory with the same compiler flags the
experiment build uses, then driven exactly as a native driver would drive it.
"""

from __future__ import annotations

import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[3]
NATIVE_CORE = REPO_ROOT / "src"
CORPUS_DIR = REPO_ROOT / "tests/native_support/corpus"
PACKAGES = CORPUS_DIR / "packages"
if str(CORPUS_DIR) not in sys.path:
    sys.path.insert(0, str(CORPUS_DIR))

import pal_native_corpus as corpus  # noqa: E402

PROBE = Path(__file__).resolve().parent / "fixture_input_probe.cpp"
SELECTIONS = [(script, wire) for script in corpus.REPLAY_NAMES for wire in corpus.WIRE_NAMES]


@pytest.fixture(scope="module")
def probe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("no C++ compiler available")
    binary = tmp_path_factory.mktemp("corpus-probe") / "fixture_input_probe"
    command = [
        compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror",
        f"-I{NATIVE_CORE / 'include'}", str(PROBE), str(NATIVE_CORE / "corpus/fixture_corpus.cpp"),
        "-o", str(binary),
    ]
    result = subprocess.run(command, capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    return binary


def run_probe(probe: Path, mode: str, script: str, wire: str, root: Path = PACKAGES) -> subprocess.CompletedProcess:
    environment = dict(os.environ, PAL_NATIVE_CORPUS_ROOT=str(root))
    return subprocess.run([str(probe), mode, script, wire], capture_output=True, text=True, env=environment)


def digest_of(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def package_path(script: str, wire: str) -> Path:
    hits = sorted(PACKAGES.glob(f"{script}.{wire}.*.palcorpus"))
    assert len(hits) == 1, f"{script}/{wire}: {hits}"
    return hits[0]


def python_ingress(script: str, wire: str) -> list[tuple[str, str, str]]:
    path = package_path(script, wire)
    view = corpus.open_fixture(path, script, wire, digest_of(path))
    try:
        return [(record["message_id"], record["text"], record["binding"]) for record in view.records("ingress")]
    finally:
        view.close()


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_select_fixture_resolves_the_same_verified_package(probe: Path, script: str, wire: str) -> None:
    result = run_probe(probe, "select", script, wire)
    assert result.returncode == 0, result.stderr
    path, digest = result.stdout.strip().split("\t")
    assert Path(path) == package_path(script, wire)
    assert digest == digest_of(Path(path))


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_fixture_input_exposes_the_indexed_ingress_view(probe: Path, script: str, wire: str) -> None:
    result = run_probe(probe, "enumerate", script, wire)
    assert result.returncode == 0, result.stderr
    lines = result.stdout.splitlines()
    assert lines[-1] == "end"
    observed = []
    for index, line in enumerate(lines[:-1]):
        number, message_id, text, binding = line.split("\t")
        assert number == str(index)
        observed.append((message_id, text, binding))
    assert observed == python_ingress(script, wire)


def test_missing_slice_fails_before_any_input(probe: Path, tmp_path: Path) -> None:
    result = run_probe(probe, "select", "ordinary", "openai_completion", root=tmp_path)
    assert result.returncode == 1
    assert "missing corpus slice" in result.stderr


def test_digest_mismatch_fails_before_any_input(probe: Path, tmp_path: Path) -> None:
    source = package_path("ordinary", "openai_completion")
    wrong = "1" * 64
    (tmp_path / f"ordinary.openai_completion.{wrong}.palcorpus").write_bytes(source.read_bytes())
    result = run_probe(probe, "select", "ordinary", "openai_completion", root=tmp_path)
    assert result.returncode == 1
    assert "does not match expected" in result.stderr


def test_header_selection_mismatch_is_diagnosed(probe: Path, tmp_path: Path) -> None:
    source = package_path("restart", "openai_completion")
    digest = digest_of(source)
    (tmp_path / f"ordinary.openai_completion.{digest}.palcorpus").write_bytes(source.read_bytes())
    result = run_probe(probe, "select", "ordinary", "openai_completion", root=tmp_path)
    assert result.returncode == 1
    assert "header does not match the selection" in result.stderr


def test_malformed_ingress_record_is_never_reported_as_end(probe: Path, tmp_path: Path) -> None:
    source = package_path("ordinary", "openai_completion")
    data = source.read_bytes().replace(b'{"message_id":"msg:1"', b'{"message_id":1', 1)
    digest = hashlib.sha256(data).hexdigest()
    (tmp_path / f"ordinary.openai_completion.{digest}.palcorpus").write_bytes(data)
    result = run_probe(probe, "enumerate", "ordinary", "openai_completion", root=tmp_path)
    assert result.returncode == 1
    assert "malformed ingress record" in result.stderr
    assert "end" not in result.stdout
