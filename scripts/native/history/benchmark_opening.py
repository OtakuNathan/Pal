"""Measure first admission and active-turn retry against the same native storage."""
import argparse
import json
from statistics import median
from time import perf_counter_ns

from pal.llm.ir import ArtifactRefPartIR, LLMMessageIR, MessageRole, TextPartIR
from pal.memory.contracts import OpeningInput
from pal.memory.native_turn_storage import NativeTurnTable, native_turn_table_factory
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnStore


def measure(text_size: int, rich: bool, samples: int) -> dict:
    import _pal_native_resident as module
    if module.HISTORY_OPENING_ENABLED != 1:
        raise RuntimeError("requires a native wheel with opening admission")
    factories = {"python_assembly": lambda: NativeTurnTable(module.HistoryTable),
                 "native_assembly": native_turn_table_factory(module)}
    text = TextPartIR("x" * text_size)
    parts = (text, ArtifactRefPartIR("document")) if rich else (text,)
    message = LLMMessageIR(MessageRole.USER, parts, message_id="opening", metadata={"source": "fixture"})
    request = OpeningInput("", message, {"_pal_input_id": "input", "conversation_tracking": True}, "timestamp", None)
    times = {phase: {name: [] for name in factories} for phase in ("first", "retry")}
    for index in range(samples):
        results = []
        for name in (reversed(factories) if index % 2 else factories):
            store = L1TurnStore(table_factory=factories[name])
            memory = MemoryService(l1_store=InMemoryL1Store(store))
            for phase in times:
                start = perf_counter_ns()
                memory.admit_l1_turn("t", request)
                times[phase][name].append((perf_counter_ns() - start) / 1000)
            results.append(store.get("t"))
        assert results[0] == results[1] and results[0] is not None
    return {"text_bytes": text_size, "rich": rich, "samples": samples, "median_us": {
        phase: {name: round(median(values), 2) for name, values in group.items()} for phase, group in times.items()}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--samples", type=int, default=61)
    parser.add_argument("--text-bytes", nargs="+", type=int, default=[1024, 65536])
    args = parser.parse_args()
    if min(args.samples, *args.text_bytes) <= 0:
        parser.error("positive samples and text sizes required")
    for size in args.text_bytes:
        for rich in (False, True):
            print(json.dumps(measure(size, rich, args.samples)), flush=True)
