"""Compare contiguous preparation with a warmed native wire projection.

Run from repository root with PYTHONPATH=python:. and a built standalone
native_model_projection_driver plus all four shape images.
"""
from __future__ import annotations

import argparse
from dataclasses import replace
import json
import math
from pathlib import Path
import statistics

from pal.llm.ir import MessageRole, PromptRegionIR, WireShape
from pal.llm.serde import message_to_payload
from tests.isolated_demo.developer.test_native_lr_projection import entry, exchange, expected, stamp, text
from tests.isolated_demo.developer.test_native_tool_model_service import tool_request


def summary(values: list[int]) -> list[float]:
    ordered = sorted(values)
    return [statistics.median(ordered) / 1000, ordered[math.ceil(.95 * len(ordered)) - 1] / 1000]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    args = parser.parse_args()
    build = args.build.resolve()
    left = (
        text(MessageRole.SYSTEM, "preamble " * 30000, "head", region=PromptRegionIR.STABLE_SYSTEM),
        text(MessageRole.USER, "settled " * 70000, "large"),
        text(MessageRole.ASSISTANT, "answer", "answer"),
    )
    active = (text(MessageRole.USER, "active " * 40000, "current", region=PromptRegionIR.ACTIVE_INPUT),)
    tail = (text(MessageRole.USER, "question", "tail"),)
    base = tool_request()

    def req(parts, instruction):
        return replace(base, messages=tuple(parts), request_instructions=instruction)

    for shape in WireShape:
        initial = entry("seal", req(tail, "warm"), segment=left, left_stamp=stamp(1))
        initial["active_order"] = [0]
        initial["active_leaves"] = [[message_to_payload(m) for m in active]]
        steps = [initial]
        for i in range(49):
            instruction = f"temporary instruction {i}"
            full = entry("full", req(left + active + tail, instruction))
            warm = entry("reuse", req(tail, instruction))
            warm["active_order"] = [0]
            steps.extend([full, warm])
        rows, seen = exchange(build, shape, steps, instructions=True)
        for i in range(49):
            assert seen[2*i+1] == seen[2*i+2]
            assert json.loads(seen[2*i+1]) == expected(shape, req(left + active + tail, f"temporary instruction {i}"))
        cold, warm = rows[17::2], rows[18::2]
        print(shape.value, len(cold), json.dumps({
            "cold prepare us median/p95": summary([row["prepare_wall_ns"] for row in cold]),
            "warm prepare us median/p95": summary([row["prepare_wall_ns"] for row in warm]),
            "min reused": min(row["reused"] for row in warm),
            "max sealed": max(row["sealed"] for row in warm),
        }), flush=True)


if __name__ == "__main__":
    main()
