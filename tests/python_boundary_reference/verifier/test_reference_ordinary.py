"""The ordinary differential trace produced by the reference child.

``ordinary_replay`` requires the same ordered tool/round history as the native
path; the committed fixture for one turn declares two provider request groups,
the two accepted ``note_read`` calls and exactly one locally accepted reply.
The evidence lanes must carry those actual observations in the frozen
``python_edge.hpp`` field order.
"""
from __future__ import annotations

import pytest

from .conftest import committed_tool_call_ids, marks, run_child, stages

WIRES = ("openai_completion", "anthropic_messages")


@pytest.mark.parametrize("wire", WIRES)
def test_ordinary_replay_records_the_real_turn(tmp_path, wire):
    call_ids = committed_tool_call_ids("ordinary", wire)
    run = run_child("ordinary", wire, tmp_path)
    assert run.returncode == 0, run.stderr
    assert run.complete, "evidence was not finalized as complete"

    header = run.header
    assert header["format"] == "pal-native-evidence/v1"
    assert header["origin"] == "reference"
    assert header["script"] == "ordinary"
    assert header["wire"] == wire
    assert header["corpus_sha256"] == run.digest
    assert header["incarnations"] == "1"
    assert not run.marker.exists()

    observed = marks(run)
    for mark in (
        "queued_user",
        "reserved",
        "effect_submitted",
        "effect_completed",
        "local_reply_accepted",
        "point_saved",
        "program_finished",
    ):
        assert mark in observed, f"missing resident mark {mark}: {observed}"
    assert observed.index("effect_submitted") < observed.index("effect_completed")
    assert observed.index("effect_completed") < observed.index("local_reply_accepted")

    provider = run.lanes("provider")
    assert len(provider) == 2, "one provider observation per actual model send"
    for record in provider:
        body, prefix, ordered_tools, replay, route = record[3:]
        assert body[0] == "json" and isinstance(body[1], dict), body
        assert isinstance(prefix, list) and prefix, "provider-visible stable prefix is empty"
        assert isinstance(ordered_tools, list) and ordered_tools
        assert replay is not None
        assert isinstance(route, dict) and route

    tool = run.lanes("tool")
    issues = [record for record in tool if record[3] == "issue"]
    results = [record for record in tool if record[3] == "result"]
    assert [record[4] for record in issues] == call_ids
    assert [record[5] for record in issues] == ["note_read", "note_read"]
    assert [record[4] for record in results] == call_ids
    assert tool.index(issues[0]) < tool.index(results[0]) < tool.index(issues[1])

    outbox = run.lanes("outbox")
    delivery = run.lanes("delivery")
    assert stages(run, "outbox") == ["accepted"]
    assert stages(run, "delivery") == ["delivered"]
    assert outbox[0][4] == delivery[0][4], "remote outcome must reference the accepted receipt"

    history = run.lanes("history")
    assert [record[3] for record in history] == ["admission", "close"]
    assert history[0][4] and history[1][4], "canonical L1 turns must be recorded"

    closure = run.lanes("closure")
    assert closure, "a completed turn must record its closure"
    assert closure[-1][3] == "completed", closure[-1]
    assert closure[-1][4] == "closed", closure[-1]
    assert closure[-1][5] in {"saved", "degraded", "not_attempted", "unconfirmed"}, closure[-1]
    assert closure[-1][7] in {"applied", "not_applied", "uncertain"}, closure[-1]
    assert isinstance(closure[-1][8], bool), closure[-1]

    resident = run.lanes("resident")
    finished = [record for record in resident if record[3] == "program_finished"]
    assert finished, "the turn exit must be recorded"
    assert finished[-1][6] in {"completed", "interrupted", "aborted"}, finished[-1]
    for record in resident:
        if record[3] == "released":
            assert record[6] in {"chat", "background"}, record


def test_pinned_legacy_reference_child(tmp_path, monkeypatch):
    import os

    root = os.environ.get("PAL_NATIVE_LEGACY_ORACLE_ROOT")
    if not root:
        pytest.skip("independent production legacy reference root not supplied")
    monkeypatch.setenv("PAL_NATIVE_SINK_REFERENCE_ROOT", root)
    result = run_child("ordinary", "openai_completion", tmp_path)
    assert result.returncode == 0, result.stderr
    assert "legacy reference revision 278746586f47da59a16db6e36b60e8378a3792bf" in result.stderr
    assert result.complete and result.header["origin"] == "reference"
    assert len(result.lanes("provider")) == 2
    assert stages(result, "tool").count("result") == 2
