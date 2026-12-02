"""Measure local Prompt Context planning on an installed native wheel.

Run the same script against successive installed wheels to compare the former
Python owner-facts planner and the native owner planner. No provider transport,
live runtime, persistence, or complete-turn latency is included.
"""
from __future__ import annotations

import argparse
import json
from statistics import median
from time import perf_counter_ns


def measure(count: int, samples: int, rounds: int) -> dict:
    import _pal_native_resident as native
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnIR, L1TurnStore

    factory = native_turn_table_factory(native)
    prefix = tuple(LLMMessageIR(MessageRole.USER if i % 2 == 0 else MessageRole.ASSISTANT,
                                (TextPartIR("x" * 1024),), message_id=f"m{i}") for i in range(count))
    stable = [LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("stable" * 2048),), message_id="system")]
    candidates = [{"key": f"instruction:p:guide:{i}", "role": "developer", "title": f"guide{i}",
                   "content": "instruction" * 128, "instruction": True} for i in range(8)]
    candidates += [{"key": "route", "role": "developer", "content": "A"},
                   {"key": "reference", "role": "user", "content": "evidence" * 64}]
    timings: dict[str, list[float]] = {"cold_plan": [], "warm_noop": [], "warm_update": []}
    for _ in range(samples):
        store = L1TurnStore((L1TurnIR("T", prefix),), table_factory=factory)
        memory = MemoryService(l1_store=InMemoryL1Store(store))
        start = perf_counter_ns()
        frozen, record = memory.prepare_l1_prompt_context_record(
            "T", stable, candidates, boundary="a", freeze_preamble=True)
        timings["cold_plan"].append((perf_counter_ns() - start) / 1e6)
        assert frozen == tuple(stable) and record.revision == 1
        start = perf_counter_ns()
        for _ in range(rounds):
            frozen, again = memory.prepare_l1_prompt_context_record(
                "T", stable, candidates, boundary="a", freeze_preamble=True)
            assert again.revision == 1
        timings["warm_noop"].append((perf_counter_ns() - start) / (rounds * 1e6))
        modified = [*candidates[:-2], {**candidates[-2], "content": "B"}, candidates[-1]]
        start = perf_counter_ns()
        _, updated = memory.prepare_l1_prompt_context_record(
            "T", stable, modified, boundary="a", freeze_preamble=True)
        timings["warm_update"].append((perf_counter_ns() - start) / 1e6)
        assert updated.revision == 2
    return {"prefix_messages": count, "bytes_per_message": 1024,
            "authored_candidates": len(candidates), "samples": samples, "noop_rounds": rounds,
            "median_ms": {name: median(values) for name, values in timings.items()}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--messages", type=int, nargs="+", default=(32, 256, 1024))
    parser.add_argument("--samples", type=int, default=7)
    parser.add_argument("--rounds", type=int, default=20)
    args = parser.parse_args()
    if min(*args.messages, args.samples, args.rounds) <= 0:
        parser.error("positive workload sizes required")
    for count in args.messages:
        print(json.dumps(measure(count, args.samples, args.rounds)), flush=True)
