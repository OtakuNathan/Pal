"""Measure resident settled-L selection, not whole-turn or provider latency.

Run with the native extension directory and Pal source on PYTHONPATH.
Each strategy runs in a separate process; both retain exact native batch pins.
"""
from __future__ import annotations

import argparse
from dataclasses import replace
import gc
import json
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
from time import perf_counter


def pss_kib() -> int:
    for line in Path("/proc/self/smaps_rollup").read_text().splitlines():
        if line.startswith("Pss:"):
            return int(line.split()[1])
    raise RuntimeError("Linux PSS unavailable")


def measure(mode: str, count: int, messages: int, chars: int, samples: int) -> dict:
    import _pal_native_resident as native
    from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR
    from pal.memory.context_view import projected_messages
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore

    store = L1TurnStore(table_factory=native_turn_table_factory(native))
    for i in range(count):
        turn = L1TurnIR(
            f"t{i}", tuple(LLMMessageIR(
                MessageRole.USER if j % 2 == 0 else MessageRole.ASSISTANT,
                (TextPartIR(f"{i}:{j}:" + "a" * chars),),
                message_id=f"m{i}:{j}",
            ) for j in range(messages)), L1TurnState.SETTLED, 1)
        store.append(turn)
    del turn
    store.begin("active", user_text="R")
    gc.collect()
    before = pss_kib()

    # Hold the warm Python source view in the compatibility strategy, as a
    # context-view cache may do. Do not charge repeat JSON decoding to it.
    source = None
    def select():
        nonlocal source
        if mode == "selected":
            selected = store.select_native_history("input")
            assert selected is not None
            return selected.batches
        if source is None:
            source = tuple(turn for turn in store.turns if turn.state != L1TurnState.ACTIVE)
        batches = []
        for turn in source:
            projected = tuple(replace(message, prompt_region=PromptRegionIR.SETTLED_HISTORY)
                              for message in projected_messages(turn, settled=True))
            batch = store.native_projection_batch(turn)
            assert batch is not None and batch.message_ids == tuple(m.message_id for m in projected)
            batches.append(batch)
        return tuple(batches)

    start = perf_counter()
    pinned = select()
    cold = perf_counter() - start
    assert sum(len(b.message_ids) for b in pinned) == count * messages
    gc.collect()
    after = pss_kib()
    times = []
    for _ in range(samples):
        start = perf_counter()
        receipt = select()
        times.append(perf_counter() - start)
        assert receipt == pinned
    if mode == "selected":
        assert all(not r.materialized for r in store.select_native_history("input").records)
    return {"mode": mode, "turns": count, "messages": count * messages,
            "chars_per_message": chars, "samples": samples,
            "cold_ms": cold * 1000, "warm_median_ms": median(times) * 1000,
            "selection_pss_delta_kib": after - before}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--turns", type=int, default=256)
    parser.add_argument("--messages", type=int, default=8)
    parser.add_argument("--chars", type=int, default=1024)
    parser.add_argument("--samples", type=int, default=100)
    parser.add_argument("--mode", choices=("compatibility", "selected"))
    args = parser.parse_args()
    if min(args.turns, args.messages, args.chars, args.samples) <= 0:
        parser.error("positive workload sizes required")
    if args.mode:
        print(json.dumps(measure(args.mode, args.turns, args.messages, args.chars, args.samples)))
        return
    for mode in ("compatibility", "selected"):
        subprocess.run([sys.executable, __file__, "--mode", mode, "--turns", str(args.turns),
                        "--messages", str(args.messages), "--chars", str(args.chars),
                        "--samples", str(args.samples)], env=os.environ, check=True)


if __name__ == "__main__":
    main()
