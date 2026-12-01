"""Canonical cross-language IR value contract; no provider or runtime state."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess

import pytest
from pal.llm.ir import (
    LLMMessageIR, LLMRequestIR, LLMResponseIR, LLMUsageIR, LLMFinishReason,
    MessageRole, MessageState, PromptRegionIR, InstructionScopeIR,
    GenerationPolicyIR, ThinkingLevel, TextPartIR, ImagePartIR, ReasoningPartIR,
    ArtifactRefPartIR, ReplayEnvelope, WireShape,
)
from pal.llm.serde import message_to_payload, request_to_payload, response_to_payload
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR, ToolDefinitionIR, EffectOutcome
from pal.shared.result_snapshot import ResultSnapshotRef


@pytest.fixture
def driver():
    value = os.environ.get("PAL_NATIVE_IR_DRIVER")
    if not value:
        pytest.skip("typed IR driver not built")
    return Path(value)


def run(driver, mode, value, *, valid=True, raw=False):
    payload = value if raw else json.dumps(value, ensure_ascii=False, separators=(",", ":"))
    result = subprocess.run([str(driver), mode], input=payload, capture_output=True, text=True, timeout=10)
    if not valid:
        assert result.returncode == 1, (result.stdout, result.stderr)
        return None
    assert result.returncode == 0, (result.stdout, result.stderr)
    return json.loads(result.stdout)


def messages():
    return (
        LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("rules"),), message_id="system", prompt_region=PromptRegionIR.STABLE_SYSTEM),
        LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("one turn"),), message_id="scope", instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE),
        LLMMessageIR(MessageRole.USER, (TextPartIR("你好"), ImagePartIR("data:image/png;base64,dummy", "image/png")), message_id="user", metadata={"order": {"z": 2, "a": [1, True, None]}}),
        LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("thought", True), ToolCallIR("call", "read", {"x": 1, "y": "value"})), message_id="assistant",
            state=MessageState.COMPLETE, replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE,"endpoint","model",{"item": {"id": "one"}}, {"source": True})),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR("call", "read", "result", False, "failed", structured={"a": [1]}, context_delivery={"notice": True},
            snapshot_refs=(ResultSnapshotRef("snap","relative/path","digest",123,"call","full"),), replay_result_ref="replay", effect=EffectOutcome.UNKNOWN),), message_id="tool"),
    )


def test_canonical_messages_all_part_types(driver):
    source = [message_to_payload(m) for m in (*messages(), LLMMessageIR(MessageRole.USER,
        (ArtifactRefPartIR("artifact", "document", "f", "summary", "available", ("view",)),), message_id="artifact"))]
    assert run(driver, "messages", source) == source
    response = run(driver, "messages", source)
    assert list(response[2]["metadata"]["order"]) == ["z", "a"]
    # A native replay identity is open to a new external shape module.
    source[3]["replay"]["wire_shape"] = "new_external_shape"
    assert run(driver, "messages", source) == source


def test_canonical_request_and_response(driver):
    req = LLMRequestIR(messages(), (ToolDefinitionIR("read", "read text", {"type": "object", "properties": {"x": {"type": "string"}}}),),
        GenerationPolicyIR(400, 0.3, ThinkingLevel.HIGH, 100, reasoning_context="all_turns"),
        model_hint="model", logical_scope_id="scope", metadata={"key": "value"}, request_instructions="temporary")
    payload = request_to_payload(req)
    assert run(driver, "request", payload) == payload
    reply = LLMResponseIR(messages()[3], LLMFinishReason.TOOL_CALLS,
        LLMUsageIR(input_tokens=100, output_tokens=3, raw_counters=(("negative", -1), ("cost", 0.2)),
            reported_fields=("input_tokens",), raw_input_tokens=110, final=True), provider_generation_id="reply", attempt_ids=("attempt",))
    payload = json.loads(json.dumps(response_to_payload(reply)))
    assert run(driver, "response", payload) == payload


def test_native_boundary_rejects_invalid_authority_and_numeric_loss(driver):
    source = message_to_payload(messages()[3]); source["role"] = "user"
    run(driver, "messages", [source], valid=False)
    source = message_to_payload(messages()[2]); source["unknown_future_field"] = True
    run(driver, "messages", [source], valid=False)
    source = message_to_payload(messages()[2]); source["metadata"] = {"oversized": 2**100}
    run(driver, "messages", [source], valid=False)
    source["metadata"] = {"allowed": 2**64-1}
    assert run(driver, "messages", [source]) == [source]
    run(driver, "messages", '[{"role":"user","role":"assistant"}]', raw=True, valid=False)
    req = request_to_payload(LLMRequestIR(messages(), (), GenerationPolicyIR(10)))
    req["messages"].append(message_to_payload(LLMMessageIR(MessageRole.USER,(ArtifactRefPartIR("a"),),message_id="a")))
    run(driver,"request",req,valid=False)


def test_frozen_left_chain_preserves_canonical_request(driver):
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("left user"),), message_id="u")
    call = LLMMessageIR(MessageRole.ASSISTANT, (ToolCallIR("c", "read", {"x": 1}),), message_id="c")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("c", "read", "result"),), message_id="r")
    right = LLMMessageIR(MessageRole.USER, (TextPartIR("right user"),), message_id="right")
    payload = request_to_payload(LLMRequestIR((user, call, result, right), (), GenerationPolicyIR(32)))
    assert run(driver, "frozen_request", {"request": payload, "segments": [1, 2]}) == payload
    # A promotion cannot cut through an unclosed tool group.
    run(driver, "frozen_request", {"request": payload, "segments": [2]}, valid=False)
