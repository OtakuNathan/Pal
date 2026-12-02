"""Compare warm budget and frozen-left admission on identical native requests."""
import argparse
from dataclasses import replace
import json
from statistics import median
from time import perf_counter_ns

from pal.llm.ir import (GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeHistoryProjection,
                        NativeProjectedMessages, PromptRegionIR, TextPartIR)
from pal.llm.native_model_invocation import NativeProjectionBridge, NativeProjectionSource
from pal.llm.native_model_service import NativeModelHost
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnStore


def measure(size: int, samples: int) -> dict:
    import _pal_native_resident as module
    store = L1TurnStore(table_factory=native_turn_table_factory(module))
    memory = MemoryService(l1_store=InMemoryL1Store(store))
    stable = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("s" * size),), message_id="sys",
                          prompt_region=PromptRegionIR.STABLE_SYSTEM, metadata={"conversation_origin": "system"})
    memory.begin_l1_turn("t", user_text="question")
    memory.prepare_l1_prompt_context_record("t", [stable], [], boundary="b", freeze_preamble=True)
    pin = memory.frozen_preamble_value().native
    if pin is None:
        raise RuntimeError("requires an installed wheel with frozen preamble batches")
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("question"),), message_id="q", prompt_region=PromptRegionIR.ACTIVE_INPUT)
    view = NativeProjectedMessages(pin.messages, (), (user,), lambda: ())
    recipe = NativeHistoryProjection(1, (), view, pin)
    request = LLMRequestIR(view, (), GenerationPolicyIR(128), logical_scope_id="scope", native_history_projection=recipe)
    requests = {"compatibility": replace(request, native_history_projection=replace(recipe, frozen_preamble=None)), "pin": request}
    timings = {name: [] for name in requests}
    host = NativeModelHost(module)
    try:
        bridge = NativeProjectionBridge(host, direct=True)
        for sample in range(samples + 1):
            evidence = []
            for name in (reversed(requests) if sample % 2 else requests):
                value = requests[name]
                start = perf_counter_ns()
                budget = host.measure_budget(name, "scope", "b", value)
                right, token = bridge.prepare(name, value)
                elapsed = perf_counter_ns() - start
                assert token and bridge.source_kind(token) == NativeProjectionSource.TABLE
                evidence.append((budget, token.count, right.messages))
                if sample:
                    timings[name].append(elapsed / 1000)
            assert evidence[0] == evidence[1]
    finally:
        host.close()
    return {"preamble_bytes": size, "samples": samples, "median_us": {k: round(median(v), 2) for k, v in timings.items()}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bytes", nargs="+", type=int, default=[1024, 65536])
    parser.add_argument("--samples", type=int, default=101)
    args = parser.parse_args()
    if min(args.samples, *args.bytes) <= 0:
        parser.error("positive sizes and sample count required")
    for size in args.bytes:
        print(json.dumps(measure(size, args.samples)), flush=True)
