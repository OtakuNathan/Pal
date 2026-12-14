"""Measure local Generate admission, not provider/network response latency.

Uses the real isolated FF/Portal model projection driver and loopback HTTP.
Run from the repo root with the test interpreter and a Release build path.
"""
from __future__ import annotations

import argparse
from dataclasses import replace
import json
from pathlib import Path
import statistics

from pal.llm.ir import MessageRole, WireShape
from tests.isolated_demo.developer.test_native_lr_projection import entry, exchange, stamp, text, tool_request


def measure(build, shape, pairs):
    base = tool_request()
    left = (
        text(MessageRole.SYSTEM, "stable instruction " * 5000, "system"),
        text(MessageRole.USER, "frozen user bytes " * 60000, "large-user"),
        text(MessageRole.ASSISTANT, "frozen assistant bytes " * 20000, "large-assistant"),
        text(MessageRole.USER, "small seam", "seam"),
    )
    right = (text(MessageRole.USER, "small dynamic request", "right"),)
    cold = replace(base, messages=left + right)
    tail = replace(base, messages=right)
    steps = [entry("seal", tail, segment=left, left_stamp=stamp(1))]
    # The cold path doesn't mutate the cached frozen prefix. Alternate
    # matching calls after warmup to reduce ordering/thermal bias.
    for _ in range(pairs):
        steps.extend([entry("full", cold), entry("reuse", tail)])
    rows, bodies = exchange(build, shape, steps)
    assert all(raw == bodies[0] for raw in bodies)
    cold_rows, warm_rows = rows[1::2], rows[2::2]
    def med(values, name):
        return round(statistics.median(row[name] for row in values), 2)
    return {
        "shape": shape.value,
        "payload_bytes": rows[0]["submitted"],
        "warm_reused_bytes": med(warm_rows,"reused"),
        "warm_new_sealed_bytes": med(warm_rows,"sealed"),
        "cold_cpu_ns": med(cold_rows,"prepare_cpu_ns"),
        "warm_cpu_ns": med(warm_rows,"prepare_cpu_ns"),
        "cold_wall_ns": med(cold_rows,"prepare_wall_ns"),
        "warm_wall_ns": med(warm_rows,"prepare_wall_ns"),
        "pairs": pairs,
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("--pairs", type=int, default=5)
    args = parser.parse_args()
    if args.pairs < 1:
        parser.error("pairs must be positive")
    print(json.dumps([measure(args.build.resolve(), shape, args.pairs) for shape in WireShape], indent=2))
