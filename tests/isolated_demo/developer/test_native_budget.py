"""Differential evidence for native input-budget arithmetic, no provider I/O."""
from __future__ import annotations

from dataclasses import replace
import json
import math
import os
from pathlib import Path
import random
import struct
import subprocess

import pytest

from pal.llm.ir import (
    GenerationPolicyIR, ImagePartIR, InstructionScopeIR, LLMMessageIR,
    LLMRequestIR, MessageRole, ReasoningPartIR, ReplayEnvelope, TextPartIR,
    WireShape,
)
from pal.llm.runtime import _estimate_request_tokens
from pal.llm.serde import request_to_payload
from pal.shared.tool_protocol import ToolCallIR, ToolDefinitionIR, ToolResultIR


@pytest.fixture
def driver():
    explicit = os.environ.get("PAL_NATIVE_BUDGET_DRIVER")
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    path = Path(explicit) if explicit else Path(root) / "native_budget_noexcept_driver" if root else None
    if path is None or not path.is_file():
        pytest.skip("native budget driver not built")
    return path


def run(driver, mode, values):
    process = subprocess.run(
        [str(driver), mode], input=json.dumps(values, ensure_ascii=False, allow_nan=False),
        capture_output=True, text=True, timeout=15,
    )
    assert process.returncode == 0, process.stderr
    return json.loads(process.stdout)


def test_python_json_byte_count_without_rendering(driver):
    values = [
        0.0, -0.0, 1.0, 1e15, 1e16, 1e-4, 1e-5, 1e-7,
        5e-324, 1.7976931348623157e308, 2**64 - 1, -(2**63),
        "中文🐔\0\x1f\r\n\\\"", "éü", {"日本語": [True, None, 1, 1.0, 1e-7, {"z": "hi", "a": "\t"}]},
    ]
    rng = random.Random(20261201)
    while len(values) < 20_000:
        value = struct.unpack("d", rng.randbytes(8))[0]
        if math.isfinite(value):
            values.append(value)
    assert run(driver, "json", values) == [len(json.dumps(v, ensure_ascii=False).encode()) for v in values]


def test_request_budget_matches_python(driver):
    scoped = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("once"),), message_id="scope",
                         instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("界面🐔"), ImagePartIR("https://example.invalid/a.png")), message_id="user")
    call = LLMMessageIR(MessageRole.ASSISTANT,
        (ReasoningPartIR("分析"), ToolCallIR("call", "工具", {"x": [1e-7, 1.0, "你好\n"]})), message_id="call")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("call", "工具", "结果", True),), message_id="result")
    replay = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("not counted"),), message_id="replay",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model", {"output": [{"id": "中文", "x": 1e16}]},
                              {"discarded": "x" * 100}))
    window = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("opaque"),), message_id="window",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model",
                              {"_pal_compaction": {"input_token_upper_bound": 1234}, "output": [{"encrypted_content": "opaque"}]}))
    tool = ToolDefinitionIR("工具", "描述🐔", {"type": "object", "default": {"x": 1e-7}})
    seq = (scoped, user, call, result, replay, window)
    requests = []
    for start in range(len(seq) + 1):
        for end in range(start, len(seq) + 1):
            request = LLMRequestIR(seq[start:end], (tool,), GenerationPolicyIR(100),
                                   request_instructions="额外说明\n")
            requests.append(request)
            requests.append(replace(request, tools=(), request_instructions=""))
    assert run(driver, "request", [request_to_payload(r) for r in requests]) == [
        _estimate_request_tokens(r) for r in requests
    ]
