"""Growing active R: identical Portal publication, projection and budget inputs.

The timed stages exclude physical publication, raw record lookup and the
final explicit compatibility oracle. Run the script under each native image.
"""
from __future__ import annotations

import argparse
import json
from dataclasses import replace
from math import ceil
from statistics import median
from time import perf_counter_ns

from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeRightMessages, PromptRegionIR, TextPartIR
from pal.llm.native_model_service import NativeModelHost
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnIR, L1TurnStore


def stats(values):
    return {"median_us": median(values), "p95_us": sorted(values)[ceil(.95 * len(values)) - 1]}


def run(messages: int, size: int, samples: int, segmented: bool = False) -> dict:
    import _pal_native_resident as native

    def authored(i: int, chars: int) -> LLMMessageIR:
        return LLMMessageIR(MessageRole.USER, (TextPartIR(f"{i}:" + "x" * chars),), message_id=f"m{i}")

    turn = L1TurnIR("r", tuple(authored(i, size) for i in range(1 if segmented else messages)))
    store = L1TurnStore((turn,), table_factory=native_turn_table_factory(native))
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    if segmented:
        for i in range(1, messages):
            assert memory.publish_native_l1_user("r", authored(i, size))
    host = NativeModelHost(native)
    tail = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("dynamic suffix"),),
                        message_id="tail", prompt_region=PromptRegionIR.ACTIVE_DYNAMIC)
    results = {"projection": [], "budget": [], "warm_budget": []}
    prior = 0
    try:
        for i in range(samples + 8):
            assert memory.publish_native_l1_user("r", authored(messages + i, 64))
            record = memory.active_l1_record("r")
            start = perf_counter_ns()
            selected = store.native_active_projection(record)
            projection_ns = perf_counter_ns() - start
            assert selected is not None and len(selected.batch.message_ids) == messages + i + 1
            right = NativeRightMessages(selected.batch, (tail,), selected.projected_right)
            request = LLMRequestIR(right, (), GenerationPolicyIR(128), logical_scope_id="scope")
            start = perf_counter_ns()
            receipt = host.measure_budget("endpoint", "scope", "boundary", request)
            budget_ns = perf_counter_ns() - start
            start = perf_counter_ns()
            warm = host.measure_budget("endpoint", "scope", "boundary", request)
            warm_ns = perf_counter_ns() - start
            assert not right.materialized and receipt.estimate == warm.estimate and receipt.estimate >= prior
            prior = receipt.estimate
            if i >= 8:
                for key, ns in (("projection", projection_ns), ("budget", budget_ns), ("warm_budget", warm_ns)):
                    results[key].append(ns / 1000)
        # The only whole transcript read in the test, outside every timed stage.
        oracle = host.measure_budget("endpoint", "oracle", "boundary", replace(request, messages=tuple(right)))
        assert oracle.estimate == prior
        return {"messages": messages, "bytes_per_message": size, "samples": samples, "segmented": segmented,
                **{name: stats(times) for name, times in results.items()}}
    finally:
        assert host.shutdown()
        host.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--messages", type=int, required=True)
    parser.add_argument("--bytes", type=int, required=True)
    parser.add_argument("--samples", type=int, default=41)
    parser.add_argument("--segmented", action="store_true")
    args = parser.parse_args()
    if min(args.messages, args.bytes, args.samples) <= 0:
        parser.error("positive workload sizes required")
    print(json.dumps(run(args.messages, args.bytes, args.samples, args.segmented)))
