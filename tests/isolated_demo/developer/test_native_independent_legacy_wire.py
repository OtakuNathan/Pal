"""Compare actual native wire generation with a separately checked-out legacy codec."""
from __future__ import annotations

from dataclasses import replace
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

from pal.llm.ir import GenerationPolicyIR, LLMRequestIR, MessageRole, PromptRegionIR, WireShape
from pal.llm.serde import request_to_payload
from tests.isolated_demo.developer.test_native_lr_projection import build, entry, exchange, stamp, text  # noqa: F401


LEGACY_COMMIT = "278746586f47da59a16db6e36b60e8378a3792bf"


@pytest.fixture(scope="module")
def legacy_root():
    if not (path := os.environ.get("PAL_NATIVE_LEGACY_ORACLE_ROOT")):
        pytest.skip("frozen independent legacy oracle checkout not supplied")
    root = Path(path).resolve()
    revision = subprocess.check_output(["git", "-C", str(root), "rev-parse", "HEAD"], text=True).strip()
    assert revision == LEGACY_COMMIT
    assert not subprocess.check_output(
        ["git", "-C", str(root), "status", "--porcelain", "--untracked-files=no"], text=True
    ).strip(), "legacy oracle has tracked edits"
    return root


def legacy_payloads(root, shape, requests):
    fixture = {"shape": shape.value, "endpoint": "endpoint", "model": "offline",
               "requests": [request_to_payload(request) for request in requests]}
    runner = Path(__file__).with_name("legacy_wire_oracle.py")
    result = subprocess.run([sys.executable, "-I", str(runner), str(root)],
                            input=json.dumps(fixture, ensure_ascii=False), text=True,
                            capture_output=True, timeout=30, cwd=root)
    assert result.returncode == 0, result.stderr
    return json.loads(result.stdout)


@pytest.mark.parametrize("shape", list(WireShape))
@pytest.mark.parametrize("copies", [1, 75000], ids=["ordinary", "large-prefix"])
def test_independent_legacy_wire_and_local_request_annotations(build, legacy_root, shape, copies):
    left = (
        text(MessageRole.SYSTEM, "fixed instructions", "system", region=PromptRegionIR.STABLE_SYSTEM),
        text(MessageRole.USER, "first question" * copies, "u1", region=PromptRegionIR.SETTLED_HISTORY),
        text(MessageRole.ASSISTANT, "first answer", "a1", region=PromptRegionIR.SETTLED_HISTORY),
    )
    right = (text(MessageRole.USER, "你好，第二轮", "u2", region=PromptRegionIR.ACTIVE_INPUT),)
    next_right = (text(MessageRole.USER, "new question", "u3", region=PromptRegionIR.ACTIVE_INPUT),)
    base = LLMRequestIR((), (), GenerationPolicyIR(128))
    owner_record = {"future_local_observation": {"revision": 1, "detail": "owner only"}}
    plain = replace(base, messages=left + right)
    annotated_left = (left[0], replace(left[1], metadata={"conversation_origin": "user"}), left[2])
    annotated_right = (replace(right[0], metadata={"conversation_timestamp": "old timestamp"}),)
    annotated = replace(base, messages=annotated_right, metadata=owner_record)
    updated = replace(annotated, messages=(replace(right[0], metadata={"conversation_timestamp": "new timestamp"}),),
                      metadata={"another_owner_record": [1, "local"]})
    successor = replace(base, messages=next_right)
    steps = [
        entry("full", plain),
        entry("seal", annotated, segment=annotated_left, left_stamp=stamp(1)),
        entry("reuse", updated),
        entry("reuse", successor),
    ]
    metrics, wire = exchange(build, shape, steps)
    assert len(metrics) == len(wire) == len(steps)
    assert wire[0] == wire[1] == wire[2], "owner annotations changed frozen semantic wire bytes"
    if copies > 1:
        for warm in metrics[2:]:
            assert warm["chunked"] and warm["reused"] >= len("first question") * copies, warm
            assert warm["sealed"] < 10000, warm
    expected = legacy_payloads(legacy_root, shape, [
        plain, replace(annotated, messages=annotated_left + annotated_right),
        replace(updated, messages=annotated_left + updated.messages), replace(successor, messages=left + next_right),
    ])
    assert [json.loads(body) for body in wire] == expected
