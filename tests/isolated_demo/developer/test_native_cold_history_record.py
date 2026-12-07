"""Differential tests for detached history, never a tool or model invocation."""
from __future__ import annotations

from copy import deepcopy
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

from pal.llm.ir import LLMMessageIR, MessageRole, MessageState, ReasoningPartIR, ReplayEnvelope, TextPartIR, WireShape
from pal.llm.serde import message_to_payload
from pal.memory.runtime_state import _turn_from_payload
from pal.shared.json_values import thaw_json


@pytest.fixture(scope="module", params=("text", "packed"))
def driver(request):
    root = Path(os.environ.get("PAL_NATIVE_MODEL_BUILD", ""))
    path = root / "native_cold_history_record_driver"
    if not path.is_file():
        pytest.skip("build native_cold_history_record_driver in the exception-disabled model build")
    def decode(record):
        import msgpack
        command = [str(path.resolve()), str(root.resolve())]
        if request.param == "packed":
            command.append("packed")
            payload = msgpack.packb(record, use_bin_type=True)
        else:
            payload = json.dumps(record, ensure_ascii=False).encode()
        result = subprocess.run(command, input=payload, capture_output=True, timeout=10, check=True)
        return json.loads(result.stdout)
    return decode


def msg(identity, role=MessageRole.USER, content="stored text", **kwargs):
    return message_to_payload(LLMMessageIR(role, (TextPartIR(content),), message_id=identity, **kwargs))


def reasoning(identity, signature, *, state=MessageState.COMPLETE, committed=False):
    return message_to_payload(LLMMessageIR(
        MessageRole.ASSISTANT, (ReasoningPartIR("historical reasoning"),),
        message_id=identity, state=state,
        replay=ReplayEnvelope(WireShape.ANTHROPIC_MESSAGES, "ep", "model",
                              {"content": [{"type": "thinking", "thinking": "historical reasoning", "signature": signature}]}),
        metadata={"committed_items": [{"item_id": "old", "item_kind": "reasoning"}] if committed else []},
    ))


def record(*messages, **fields):
    return {"turn_id": "saved", "state": "settled", "revision": 5, "metadata": {"owner_data": {"title": "历史"}},
            "messages": list(messages), **fields}


def oracle(payload):
    legacy = os.environ.get("PAL_NATIVE_COLD_HISTORY_LEGACY_ROOT")
    if legacy:
        root = Path(legacy).resolve()
        program = """
import json, sys
from pathlib import Path
from pal.memory import runtime_state
from pal.llm.serde import message_to_payload
from pal.shared.json_values import thaw_json
root = Path(sys.argv[1]) / 'src'
assert Path(runtime_state.__file__).resolve().is_relative_to(root)
try:
    value = runtime_state._turn_from_payload(json.load(sys.stdin))
    result = {"turn_id": value.turn_id, "state": value.state.value, "revision": value.revision,
              "metadata": thaw_json(value.metadata), "messages": [message_to_payload(m) for m in value.messages]}
    print(json.dumps({"record": result}))
except ValueError as error:
    print(json.dumps({"error": str(error)}))
"""
        response = subprocess.run([sys.executable, "-c", program, str(root)], cwd=root,
                                  env={**os.environ, "PYTHONPATH": str(root / "src")},
                                  input=json.dumps(payload), text=True, capture_output=True,
                                  check=True, timeout=10)
        result = json.loads(response.stdout)
        if "error" in result:
            raise ValueError(result["error"])
        return result["record"]
    value = _turn_from_payload(deepcopy(payload))
    return {"turn_id": value.turn_id, "state": value.state.value, "revision": value.revision,
            "metadata": thaw_json(value.metadata), "messages": [message_to_payload(message) for message in value.messages]}


@pytest.mark.parametrize("payload", [
    record(),
    record(msg("u"), msg("a", MessageRole.ASSISTANT, "回答")),
    record(msg("u", content="a\x00\n한글"), msg("a", MessageRole.ASSISTANT, "finished"), state="active"),
    record(msg("u"), msg("a", MessageRole.ASSISTANT, "incomplete", state=MessageState.INCOMPLETE)),
    record(msg("u"), msg("a", MessageRole.ASSISTANT, "draft", state=MessageState.IN_PROGRESS), state="active"),
    record(msg("u"), reasoning("draft", "", state=MessageState.IN_PROGRESS), state="active"),
    record(msg("u"), reasoning("draft", ""), state="interrupted"),
    record(msg("u"), reasoning("accepted", "signature", committed=True), state="interrupted"),
    record(msg("u"), reasoning("accepted", "", committed=True), state="interrupted"),
    record(msg("u"), reasoning("accepted", "signature"), state="aborted"),
    {"turn_id": "legacy", "messages": [{"message_id": "u", "parts": [{"kind": "text", "text": "old"}]}]},
])
def test_detached_record_conversion_matches_legacy(driver, payload):
    expected = oracle(payload)
    reply = driver(payload)
    assert reply == {"code": 0, "record": expected}
    # Reimport of the normalized record doesn't change the archived evidence.
    assert driver(reply["record"]) == reply


@pytest.mark.parametrize("invalid", [
    {}, {"turn_id": "x", "messages": {}},
    record(msg("u"), turn_id=" "),
    record(msg("u"), revision=-1),
    record(msg("u"), metadata=[]),
    record(msg("u"), msg("u")),
    record({"message_id": "u", "parts": False}),
])
def test_invalid_record_returns_typed_refusal(driver, invalid):
    reply = driver(invalid)
    assert reply["code"] != 0
    assert reply["diagnostic"]
    assert "record" not in reply


def test_historical_observation_records_are_conserved_or_conservatively_removed(driver):
    from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

    def observation(identity, *, draft=False, replay=None):
        return message_to_payload(LLMMessageIR(
            MessageRole.ASSISTANT,
            (TextPartIR("historical observation"), ToolCallIR(name="fixture_observation", call_id="old", arguments={})),
            message_id=identity, state=MessageState.IN_PROGRESS if draft else MessageState.COMPLETE,
            replay=replay))
    result = message_to_payload(LLMMessageIR(
        MessageRole.TOOL, (ToolResultIR("old", "fixture_observation", "archived observation"),), message_id="result"))
    replay = ReplayEnvelope(WireShape.ANTHROPIC_MESSAGES, "ep", "model", {
        "content": [{"type": "text", "text": "historical observation"},
                    {"type": "tool_use", "id": "old", "name": "fixture_observation", "input": {}}],
    })
    for payload in (
        record(msg("u"), observation("a"), result),
        record(msg("u"), observation("a"), state="active"),
        record(msg("u"), result, state="interrupted"),
        record(msg("u"), observation("a"), observation("a2"), result, state="interrupted"),
        record(msg("u"), observation("a", replay=replay), state="interrupted"),
    ):
        assert driver(payload) == {"code": 0, "record": oracle(payload)}
    contradictory = record(msg("u"), observation("draft", draft=True), result, state="active")
    with pytest.raises(ValueError, match="consumed tool calls"):
        oracle(contradictory)
    reply = driver(contradictory)
    assert reply["code"] != 0 and "consumed tool calls" in reply["diagnostic"] and "record" not in reply


def test_standalone_reference_inspector_only_reads_original_explicit_fields():
    import msgpack
    from pal.memory.persistence.owner import snapshot_references
    from pal.shared.result_snapshot import ResultSnapshotRef
    from pal.shared.tool_protocol import ToolResultIR

    root = Path(os.environ.get("PAL_NATIVE_MODEL_BUILD", ""))
    path = root / "native_cold_history_record_driver"
    if not path.is_file():
        pytest.skip("build native_cold_history_record_driver")
    ref = ResultSnapshotRef("explicit", "/fixture/ref", "digest", 5)
    fake = ResultSnapshotRef("unrelated", "/fixture/other", "digest", 1)
    rows = [record(message_to_payload(LLMMessageIR(
        MessageRole.TOOL, (ToolResultIR("call", "fixture", "old", snapshot_refs=(ref,),
                                        structured={"unrelated": fake.to_dict()}),),
        message_id="result")),
        msg("draft", MessageRole.ASSISTANT, state=MessageState.IN_PROGRESS,
            metadata={"result_snapshots": [{**ref.to_dict(), "size_bytes": "9"}]}))]
    def inspect(value, mode="refs"):
        response = subprocess.run([str(path.resolve()), str(root.resolve()), mode],
                                  input=msgpack.packb(value, use_bin_type=True),
                                  capture_output=True, check=True, timeout=10)
        return json.loads(response.stdout)
    reply = inspect(rows)
    assert reply["code"] == 0 and reply["facts"]["count"] == 1
    refs = {}
    for item in reply["facts"]["references"]:
        value = ResultSnapshotRef.from_dict(item)
        refs[value.snapshot_id] = value
    assert tuple(refs.values()) == snapshot_references({"modules": {"memory": {"payload": {"l1_turns": rows}}}})
    assert fake.snapshot_id not in refs
    assert inspect([{"messages": None}])["code"] != 0
    legacy = inspect(rows, "typed-refs")
    assert legacy["code"] == 0 and legacy["count"] == 1 and legacy["references"] == []
    assert json.loads(legacy["legacy"]) == reply["facts"]["references"]
    rows[0]["messages"][-1]["metadata"]["result_snapshots"][0]["size_bytes"] = 9
    typed = inspect(rows, "typed-refs")
    assert typed["code"] == 0 and typed["count"] == 1 and typed["legacy"] is None
    assert typed["references"] == [{**ref.to_dict(), "size_bytes": 9}]
    assert inspect([{"messages": None}], "typed-refs")["code"] != 0
