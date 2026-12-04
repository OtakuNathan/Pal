"""The process-facing semantic value contract is symmetric and strict."""
from copy import deepcopy
from dataclasses import replace

import pytest

from pal.llm.ir import (GenerationPolicyIR, ImagePartIR, LLMMessageIR, LLMRequestIR, MessageRole,
                        PromptRegionIR, ReasoningPartIR, ReplayEnvelope, TextPartIR, ThinkingLevel, WireShape)
from pal.llm.serde import request_from_payload, request_to_payload
from pal.shared.tool_protocol import ToolCallIR, ToolDefinitionIR, ToolResultIR


def request():
    return LLMRequestIR((
        LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable"),), message_id="s", prompt_region=PromptRegionIR.STABLE_SYSTEM),
        LLMMessageIR(MessageRole.USER, (TextPartIR("image"), ImagePartIR("data:image/png;base64,AAEC")), message_id="u"),
        LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("proof"), ToolCallIR("call", "one", {"v": 3})),
                     message_id="a", replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model",
                                                          {"output": []})),
        LLMMessageIR(MessageRole.TOOL, (ToolResultIR("call", "one", "result"),), message_id="r"),
    ), (ToolDefinitionIR("one", "description", {"type": "object"}),),
        GenerationPolicyIR(128, temperature=0.2, thinking_level=ThinkingLevel.HIGH), model_hint="model",
        logical_scope_id="scope", metadata={"turn_id": "turn"}, request_instructions="specific")


def test_canonical_semantic_request_round_trip():
    authored = request()
    payload = request_to_payload(authored)
    assert request_to_payload(request_from_payload(payload)) == payload
    assert request_from_payload(payload) == authored


@pytest.mark.parametrize("change", [
    lambda row: row.update(provider_payload={"model": "other"}),
    lambda row: row["policy"].update(max_output_tokens=True),
    lambda row: row["policy"].update(max_output_tokens="128"),
    lambda row: row["policy"].update(temperature=True),
    lambda row: row["policy"].update(temperature=float("nan")),
    lambda row: row["policy"].update(unknown="provider"),
    lambda row: row["messages"][1]["parts"][0].update(text=12),
    lambda row: row["messages"][0].update(role="unknown"),
    lambda row: row["messages"][2].update(extra_body={"store": True}),
    lambda row: row["tools"][0].update(name=123),
    lambda row: row["tools"][0].update(input_schema=[]),
    lambda row: row.update(logical_scope_id=123),
    lambda row: row.update(request_instructions=False),
])
def test_rpc_semantic_decoder_refuses_noncanonical_fields(change):
    payload = deepcopy(request_to_payload(request()))
    change(payload)
    with pytest.raises(ValueError, match="invalid canonical semantic request"):
        request_from_payload(payload)
