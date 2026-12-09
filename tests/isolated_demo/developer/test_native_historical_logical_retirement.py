"""Historical inline results retire through the actual passive logical owner.

All tool calls/results are synthetic historical data. No tool is registered,
called, or granted file access. The independent legacy process supplies the
canonical records, wire representation, and expected logical retirement.
"""
from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys

import pytest

from pal.memory.persistence.journal import open_resident_journal
from tests.isolated_demo.developer.test_native_bundle_deployment import (
    _build, _command, _environment, _run, _seed, provider, compact_gate,
)  # noqa: F401
from tests.isolated_demo.developer.test_native_historical_artifact_projection import _resident


def _legacy_fixture(tmp_path, logical, snapshot=False):
    root = os.environ.get("PAL_NATIVE_CATALOGUE_LEGACY_ROOT")
    if not root:
        pytest.skip("pinned independent legacy source required")
    legacy = Path(root).resolve()
    assert subprocess.check_output(["git", "-C", str(legacy), "rev-parse", "HEAD"], text=True).strip() == "278746586f47da59a16db6e36b60e8378a3792bf"
    assert not subprocess.check_output(["git", "-C", str(legacy), "status", "--porcelain", "--", "src"], text=True).strip()
    home = tmp_path / "oracle-home"
    home.mkdir()
    script = """
import copy, json, sys
from pal.execution.session_state import FileSnapshot, FileResultLease, InMemoryLogicalExecutionState
from pal.llm.ir import LLMMessageIR, MessageRole, LLMRequestIR, GenerationPolicyIR, WireShape
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR
from pal.llm.serde import message_to_payload
from pal.llm.shapes.openai_completion import OpenAICompletionCodec
from pal.llm.shapes.base import ShapeContext
from pal.shared.result_snapshot import ResultSnapshotRef
fixture = json.load(sys.stdin)
state = fixture["logical"]
session = state["sessions"]["pal:resident"]
session["snapshots"]["fixture:logical-only"] = FileSnapshot("fixture:logical-only", "fixture-digest", 8, False, 1, 6).to_dict()
for identity in ("closed-result", "older-retained-result", "unrelated-result"):
    session["file_results"][identity] = FileResultLease(identity, "fixture:logical-only", "fixture-digest", 8,
                                                       ((1, 3),), created_user_turn=1).to_dict()
state["sessions"]["other:fixture"] = copy.deepcopy(session)
owner = InMemoryLogicalExecutionState()
owner.install_prepared_state(owner.prepare_restore_state(state))
before = owner.snapshot_state()
removed = owner.retire_results(execution_lifetime_id="pal:resident", result_ids=("closed-result", "older-retained-result"))
assert removed == ("closed-result", "older-retained-result")
after = owner.snapshot_state()
refs = (ResultSnapshotRef("a"*32, "/private-fixture-never-opened", "b"*64, 42, "closed-result"),) if fixture["snapshot"] else ()
call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("closed-result", "read_checklist", {}),), message_id="historical-tool-call")
result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("closed-result", "read_checklist", "synthetic closed result", snapshot_refs=refs),),
                     message_id="historical-tool-result")
request = LLMRequestIR((call, result), (), GenerationPolicyIR(64, tool_choice="none"))
context = ShapeContext(WireShape.OPENAI_COMPLETION, "fixture-offline", "offline")
wire = OpenAICompletionCodec().encode(request, context).payload["messages"]
print(json.dumps({"before": before, "after": after, "raw": [message_to_payload(call), message_to_payload(result)], "wire": wire}))
"""
    result = subprocess.run(
        [sys.executable, "-c", script], cwd=legacy,
        env={"PATH": os.environ["PATH"], "HOME": str(home), "PYTHONPATH": str(legacy / "src"),
             "PYTHONNOUSERSITE": "1", "LANG": "C.UTF-8"},
        input=json.dumps({"logical": logical, "snapshot": snapshot}), capture_output=True, text=True, timeout=20,
    )
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


@pytest.mark.parametrize(("provider", "operation"), [(None, "compact"), (None, "reset"), ("bad_compact", "failed"), (None, "snapshot")],
                         indirect=["provider"])
def test_historical_inline_result_retirement_on_actual_resident(tmp_path, provider, operation):
    root = tmp_path / "r"
    url, seen = provider
    db = _seed(root, url)
    with sqlite3.connect(db) as connection:
        connection.execute("UPDATE llm_endpoints SET supports_tools=1")
    executable = _build() / "pal-native"
    started = _run(executable, root, "private initial history\n/quit\n")
    assert started[1]["event"] == "reply"
    journal = open_resident_journal(root)
    checkpoint = journal.read()
    assert checkpoint["sequence"] == 1
    execution = checkpoint["modules"]["execution"]["payload"]
    oracle = _legacy_fixture(tmp_path, execution["logical_execution"], snapshot=operation == "snapshot")
    execution["logical_execution"] = oracle["before"]
    turn = checkpoint["modules"]["memory"]["payload"]["l1_turns"][0]
    original = turn["messages"]
    turn["messages"] = [*original[:-1], *oracle["raw"], original[-1]]
    turn["metadata"]["compact_retained_result_refs"] = ["older-retained-result"]
    assert journal.save(checkpoint) and journal.sequence == 2
    journal.close()
    if operation == "snapshot":
        result = subprocess.run(_command(executable, root), env=_environment(), input="", capture_output=True, text=True, timeout=30)
        assert result.returncode != 0
        assert "reference_owner" in result.stdout + result.stderr or "restore" in result.stdout + result.stderr
        assert len(seen) == 1
        assert open_resident_journal(root, read_only=True).read()["sequence"] == 2
        return

    # Confirm actual ordinary history wire first. This is historical replay,
    # not a tool invocation; the provider never emits tool calls.
    ready, replies = asyncio.run(_resident(root, executable, ["private after historical result"]))
    assert ready["checkpoint"] == 2
    assert replies[0][-1]["type"] == "llm_done", replies
    assert len(seen) == 2 and all(row in seen[-1]["messages"] for row in oracle["wire"]), seen
    assert not seen[-1].get("tools")
    before = open_resident_journal(root, read_only=True).read()
    old_execution = before["modules"]["execution"]["payload"]
    # Independently authored legacy expectation plus the already committed
    # ordinary user turn. The lease retirement must not change the clock.
    expected_after = old_execution["logical_execution"].copy()
    expected_after = json.loads(json.dumps(expected_after))
    expected_after["sessions"]["pal:resident"]["file_results"] = oracle["after"]["sessions"]["pal:resident"]["file_results"]

    command = "/reset-confirmed" if operation == "reset" else "/compact"
    ready, replies = asyncio.run(_resident(root, executable, [command]))
    assert ready["checkpoint"] == before["sequence"]
    after = open_resident_journal(root, read_only=True).read()
    actual = after["modules"]["execution"]["payload"]
    if operation == "failed":
        assert replies[0][-1]["type"] == "error", replies
        assert actual == old_execution
        assert after["modules"]["memory"]["payload"]["l1_turns"] == before["modules"]["memory"]["payload"]["l1_turns"]
        assert len(seen) == 3 and not list((root / "data/conversation-history").glob("*.jsonl"))
        return
    assert replies[0][-1]["type"] == "done", replies
    if operation == "compact":
        assert len(seen) == 3 and all(row in seen[-1]["messages"] for row in oracle["wire"])
        assert actual["logical_execution"] == expected_after
        assert actual["turn_contexts"] == old_execution["turn_contexts"]
    else:
        assert len(seen) == 2 and actual["logical_execution"] == {"sessions": {}}
        assert actual["turn_contexts"] == {}
    assert actual["result_snapshots"] == {"refs": []}
    ready, replies = asyncio.run(_resident(root, executable, ["private after logical retirement"]))
    assert replies[0][-1]["type"] == "llm_done", replies
    assert "closed-result" not in json.dumps(seen[-1])
    assert "private after logical retirement" in json.dumps(seen[-1])
    assert not seen[-1].get("tools")
