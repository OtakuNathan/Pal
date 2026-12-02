"""Isolated native active-R request and budget boundary benchmark.

Both paths use the same native model host and identical active history.
The compatibility path retains its already constructed Python projection.
No network request is sent. Native active facts are reusable only for the
same exact immutable batch; a different record receipt cannot reuse them.
"""
from __future__ import annotations

import argparse
import json
from dataclasses import replace
from statistics import median
from time import perf_counter


def run(messages: int, chars: int, samples: int) -> None:
    import _pal_native_resident as native
    from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole,
                            NativeRightMessages, PromptRegionIR, TextPartIR)
    from pal.llm.native_model_service import NativeModelHost
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnStore

    turn = L1TurnIR("active", tuple(LLMMessageIR(
        MessageRole.USER if i % 2 == 0 else MessageRole.ASSISTANT,
        (TextPartIR(f"{i}:" + "a" * chars),), message_id=f"m{i}",
    ) for i in range(messages)))
    store = L1TurnStore((turn,), table_factory=native_turn_table_factory(native))
    start = perf_counter()
    selected = store.native_active_projection(turn)
    assert selected is not None
    cold_pin_us = (perf_counter() - start) * 1e6
    tail = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("dynamic suffix"),),
                        message_id="dynamic", prompt_region=PromptRegionIR.ACTIVE_DYNAMIC)
    native_view = NativeRightMessages(selected.batch, (tail,), selected.projected_right)
    portable = tuple(replace(message, prompt_region=PromptRegionIR.ACTIVE_INPUT if i == 0
                             else PromptRegionIR.ACTIVE_HISTORY) for i, message in enumerate(turn.messages)) + (tail,)
    requests = {
        "native": LLMRequestIR(native_view, (), GenerationPolicyIR(128), logical_scope_id="native"),
        "compatibility": LLMRequestIR(portable, (), GenerationPolicyIR(128), logical_scope_id="compatibility"),
    }
    host = NativeModelHost(native)
    try:
        first = {}
        metrics = {mode: {"request": [], "budget": []} for mode in requests}
        for mode, request in requests.items():
            start = perf_counter()
            receipt = host.measure_budget("endpoint", mode, "boundary", request)
            first[mode] = ((perf_counter() - start) * 1e6, receipt.estimate)
        assert first["native"][1] == first["compatibility"][1]
        for i in range(samples):
            for mode in (("native", "compatibility") if i % 2 == 0 else ("compatibility", "native")):
                request = requests[mode]
                start = perf_counter()
                value = host._request("endpoint", request, 1000)
                metrics[mode]["request"].append((perf_counter() - start) * 1e6)
                start = perf_counter()
                receipt = host.measure_budget("endpoint", mode, "boundary", request)
                metrics[mode]["budget"].append((perf_counter() - start) * 1e6)
                assert receipt.estimate == first[mode][1]
                assert len(value) == (4 if mode == "native" else 3)
        assert not native_view.materialized
        print(json.dumps({"messages": messages, "chars": chars, "samples": samples,
                          "cold_pin_us": cold_pin_us, "cold_budget_us": {k: v[0] for k, v in first.items()},
                          "warm": {mode: {name: median(times) for name, times in data.items()}
                                   for mode, data in metrics.items()}}))
    finally:
        assert host.shutdown()
        host.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--messages", type=int, default=512)
    parser.add_argument("--chars", type=int, default=1024)
    parser.add_argument("--samples", type=int, default=90)
    args = parser.parse_args()
    if min(args.messages, args.chars, args.samples) <= 0:
        parser.error("positive workload sizes required")
    run(args.messages, args.chars, args.samples)
