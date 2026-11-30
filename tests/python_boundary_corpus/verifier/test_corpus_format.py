"""Committed corpus inventory, selection naming and static contract invariants.

These checks read the package bytes directly (corpus_support), so they hold the
producer to the frozen contract rather than to its own authoring helpers.
"""

from __future__ import annotations

import subprocess
import sys

import pytest

import corpus_support as support

SELECTIONS = support.SELECTIONS


def test_packages_directory_holds_only_the_twenty_two_slices() -> None:
    present = sorted(path.name for path in support.PACKAGES.glob("*.palcorpus"))
    expected = {
        f"{script}.{wire}.{support.digest_of(support.package_path(script, wire))}.palcorpus"
        for script, wire in SELECTIONS
    }
    assert len(present) == len(SELECTIONS)
    assert sorted(expected) == present
    assert sorted(path.name for path in support.PACKAGES.iterdir()) == present


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_slice_name_carries_its_own_digest_and_selection(script: str, wire: str) -> None:
    path = support.package_path(script, wire)
    digest = support.digest_bytes(path.read_bytes())
    assert path.name == f"{script}.{wire}.{digest}.palcorpus"
    header, records = support.parse_package(path)
    assert header["script"] == script
    assert header["wire"] == wire
    assert records, "a committed slice must carry records"


@pytest.mark.parametrize(("script", "wire"), SELECTIONS)
def test_static_contract_invariants(script: str, wire: str) -> None:
    problems = support.static_problems(script, wire)
    assert problems == [], f"{script}/{wire}: " + "; ".join(problems)


def test_static_invariants_reject_mutated_records() -> None:
    """Negative control: the invariant checker actually bites on each contract class."""
    script, wire = "ordinary", "openai_completion"
    header, records = support.parse_package(support.package_path(script, wire))
    assert support.contract_problems(script, wire, header, records) == []

    def positions(stream: str) -> list[int]:
        return [index for index, (tag, _) in enumerate(records) if tag == stream]

    def mutated(stream: str, index: int, **changes) -> list[tuple[str, dict]]:
        copy = [(tag, dict(record)) for tag, record in records]
        position = positions(stream)[index]
        copy[position] = (stream, {**copy[position][1], **changes})
        return copy

    fault_step = ("schedule", {
        "incarnation": 1, "boundary": "delivery_pending", "occurrence": 1,
        "stimulus": script, "fault": "revoked", "site": "remote_delivery", "visit": 1,
    })
    cases = {
        "duplicate_message_id": records[:1] + [records[0]] + records[1:],
        "request_gap": mutated("provider_frames", len(positions("provider_frames")) - 1, request=9),
        "frame_without_last": mutated("provider_frames", len(positions("provider_frames")) - 1, last=False),
        "unknown_tool_call": mutated("tool_responses", 0, call_id="call_999"),
        "reply_slot_gap": mutated("transport_responses", 0, reply_id="reply:3"),
        "incompatible_fault_site": records + [fault_step],
    }
    for name, candidate in cases.items():
        assert candidate != records, name
        assert support.contract_problems(script, wire, header, candidate), f"{name} was not reported"


def test_authoring_is_deterministic_and_matches_the_committed_bytes(tmp_path) -> None:
    """No second generator: re-authoring reproduces the committed bytes exactly."""
    script = support.CORPUS_DIR / "author_corpus.py"
    checked = subprocess.run(
        [sys.executable, "-B", str(script), "--check"],
        capture_output=True, text=True, cwd=str(support.REPO_ROOT),
    )
    assert checked.returncode == 0, checked.stderr
    written = subprocess.run(
        [sys.executable, "-B", str(script), "--out", str(tmp_path)],
        capture_output=True, text=True, cwd=str(support.REPO_ROOT),
    )
    assert written.returncode == 0, written.stderr
    authored = {path.name: path.read_bytes() for path in tmp_path.glob("*.palcorpus")}
    committed = {path.name: path.read_bytes() for path in support.PACKAGES.glob("*.palcorpus")}
    assert authored == committed


def test_reader_spellings_are_the_frozen_contract_literals(corpus) -> None:
    assert tuple(corpus.REPLAY_NAMES) == support.REPLAYS
    assert tuple(corpus.WIRE_NAMES) == support.WIRES
    assert tuple(corpus.GATE_NAMES) == support.GATES
    assert tuple(corpus.FAULT_NAMES) == support.FAULTS
    assert tuple(corpus.SITE_NAMES) == support.SITES
    assert tuple(corpus.STREAM_NAMES) == support.STREAMS
    assert corpus.MAGIC == support.MAGIC
    assert corpus.FORMAT_VERSION == support.FORMAT_VERSION
    assert isinstance(corpus.FixtureError, type) and issubclass(corpus.FixtureError, Exception)
