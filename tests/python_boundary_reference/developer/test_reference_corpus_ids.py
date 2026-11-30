"""Evidence that the committed corpus fixes wire-specific tool-call ids.

The reference records the exact accepted provider call id; for
``anthropic_messages`` the authored packages use ``toolu_NN`` while
``openai_completion`` uses ``call_N`` (``author_corpus._call_id``), and
``pal_native_corpus.pyi`` requires keeping those authored wire ids. This test
pins that corpus fact so recorded evidence stays comparable with it.
"""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

WORKSPACE = Path(__file__).resolve().parents[3]
CORPUS = WORKSPACE / "experiments" / "native_core" / "corpus"
if str(CORPUS) not in sys.path:
    sys.path.insert(0, str(CORPUS))


def _tool_response_ids(script: str, wire: str) -> list[str]:
    corpus = pytest.importorskip("pal_native_corpus")
    packages = sorted((CORPUS / "packages").glob(f"{script}.{wire}.*.palcorpus"))
    assert len(packages) == 1
    package = packages[0]
    view = corpus.open_fixture(package, script, wire, package.name.split(".")[2])
    try:
        return [str(record["call_id"]) for record in view.records("tool_responses")]
    finally:
        view.close()


def test_committed_tool_call_ids_are_wire_specific() -> None:
    assert _tool_response_ids("ordinary", "openai_completion") == ["call_1", "call_2"]
    assert _tool_response_ids("ordinary", "anthropic_messages") == ["toolu_01", "toolu_02"]
