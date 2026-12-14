"""Shared fixtures for the python_boundary_corpus verifier corpus.

The C++ probe is built once per session with the experiment's own warning flags
into a pytest temporary directory (never the worktree) and driven exactly as a
native driver drives ``select_fixture`` / ``fixture_input``.
"""

from __future__ import annotations

import os
import shutil
import subprocess
from collections.abc import Callable
from pathlib import Path

import pytest

import corpus_support as support


@pytest.fixture(scope="session")
def probe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("no C++ compiler available for the corpus surface probe")
    binary = tmp_path_factory.mktemp("corpus-verifier") / "corpus_probe"
    command = [
        compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wpedantic",
        f"-I{support.NATIVE_INCLUDE}",
        str(Path(__file__).resolve().parent / "corpus_probe.cpp"),
        str(support.REPO_ROOT / "src/corpus/fixture_corpus.cpp"),
        "-o", str(binary),
    ]
    result = subprocess.run(command, capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    return binary


@pytest.fixture(scope="session")
def run_probe(probe: Path) -> Callable[..., subprocess.CompletedProcess[str]]:
    def call(mode: str, script: str, wire: str, index: int | None = None,
             root: Path | None = support.PACKAGES) -> subprocess.CompletedProcess[str]:
        environment = dict(os.environ)
        environment.pop("PAL_NATIVE_CORPUS_ROOT", None)
        if root is not None:
            environment["PAL_NATIVE_CORPUS_ROOT"] = str(root)
        arguments = [str(probe), mode, script, wire]
        if index is not None:
            arguments.append(str(index))
        return subprocess.run(arguments, capture_output=True, text=True, env=environment)

    return call


@pytest.fixture(scope="session")
def corpus():
    return support.reader()
