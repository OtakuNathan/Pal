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
from tests.test_native_live_bridge import native_module  # noqa: F401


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


def test_portal_native_usage_boundary_exact_semantics(native_module):
    from pal.llm.context_budget import UsageBoundary, message_fingerprint
    from pal.llm.ir import PromptRegionIR
    from pal.llm.native_model_service import NativeModelHost

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    system = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("固定"),), message_id="system",
                          prompt_region=PromptRegionIR.STABLE_SYSTEM)
    old = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("local"),), message_id="old",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model", {"a": 1, "b": 2}),
        prompt_region=PromptRegionIR.SETTLED_HISTORY)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="user")
    response = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("hi"),), message_id="response")
    tail = LLMMessageIR(MessageRole.USER, (TextPartIR("next🐔"),), message_id="next")
    tools = (ToolDefinitionIR("read", "描述", {"x": 1, "y": True}),)
    base = LLMRequestIR((system, old, user), tools, GenerationPolicyIR(100), request_instructions="once")
    boundary = UsageBoundary(tuple(message_fingerprint(m) for m in (*base.messages, response)),
                             base.tools, base.policy.reasoning_context, 142, base.request_instructions)
    successor = replace(base, messages=(*base.messages, response, tail))
    cases = [
        successor,
        replace(successor, messages=(replace(system, message_id="renamed", metadata={"local": 1}), old, user, response, tail)),
        replace(successor, messages=(replace(system, parts=(TextPartIR("其他"),)), old, user, response, tail)),
        replace(successor, messages=(system, replace(old, replay=replace(old.replay, payload={"b": 2, "a": 1})), user, response, tail)),
        replace(successor, messages=(system, replace(old, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC), user, response, tail)),
        replace(successor, messages=(system, replace(old, parts=(TextPartIR("ignored by replay"),)), user, response, tail)),
        replace(successor, messages=(*base.messages, response)),
        replace(successor, request_instructions="another"),
        replace(successor, tools=(ToolDefinitionIR("read", "描述", {"y": 1, "x": 1.0}),)),
        replace(successor, tools=(ToolDefinitionIR("read", "different", {"x": 1, "y": True}),)),
        replace(successor, policy=replace(successor.policy, reasoning_context="current_turn")),
    ]
    host = NativeModelHost(native_module)
    try:
        host.remember_budget("endpoint", "scope", "boundary", base, response, 142)
        for request in cases:
            measured = host.measure_budget("endpoint", "scope", "boundary", request)
            rest = boundary.tail(request)
            delta = replace(request, messages=rest, tools=(),
                request_instructions="" if request.request_instructions == boundary.request_instructions
                else request.request_instructions) if rest is not None else request
            growth = _estimate_request_tokens(delta) if delta.messages or delta.tools or delta.request_instructions else 0
            baseline = boundary.tokens if rest is not None else 0
            assert (measured.estimate, measured.growth, measured.baseline, measured.matched) == (
                growth + baseline, growth, baseline, rest is not None
            )
        assert not host.measure_budget("endpoint", "different", "boundary", successor).matched
        host.retain_endpoints(())
        assert not host.measure_budget("endpoint", "scope", "boundary", successor).matched
    finally:
        host.close()
