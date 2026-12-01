"""Compare base-record ownership in separate processes on identical local IR.

This deliberately measures the Python compatibility edge, not the future
native model/visibility path, and runs without a real runtime or provider.
"""
from __future__ import annotations

import argparse
import gc
import json
import os
from pathlib import Path
import subprocess
import sys
import time


def pss_kib() -> int:
    for line in Path("/proc/self/smaps_rollup").read_text().splitlines():
        if line.startswith("Pss:"):
            return int(line.split()[1])
    raise RuntimeError("Linux PSS unavailable")


def measure(mode: str, count: int, messages: int) -> dict:
    import _pal_native_resident as native
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore

    store = L1TurnStore(table_factory=native_turn_table_factory(native) if mode == "native" else None)
    gc.collect()
    before = pss_kib()
    start = time.perf_counter()
    for i in range(count):
        turn = L1TurnIR(
            f"t{i}",
            tuple(LLMMessageIR(
                MessageRole.USER if j % 2 == 0 else MessageRole.ASSISTANT,
                (TextPartIR(f"{i}:{j}:" + "a" * 1024),),
                message_id=f"m{i}:{j}", metadata={"index": j},
            ) for j in range(messages)),
            state=L1TurnState.SETTLED,
            metadata={"turn_index": i},
        )
        store.append(turn)
    del turn
    admitted = time.perf_counter() - start
    gc.collect()
    after = pss_kib()
    start = time.perf_counter()
    for i in range(count):
        assert store.get(f"t{i}").messages[0].text.startswith(f"{i}:")
    reads = time.perf_counter() - start
    return {"mode": mode, "turns": count, "messages": count * messages,
            "admission_seconds": admitted, "compatibility_reads_seconds": reads,
            "base_pss_kib": before, "owned_pss_kib": after, "pss_delta_kib": after - before}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--turns", type=int, default=500)
    parser.add_argument("--messages", type=int, default=16)
    parser.add_argument("--mode", choices=("native", "python"))
    args = parser.parse_args()
    if args.turns <= 0 or args.messages <= 0:
        parser.error("positive workload sizes required")
    if args.mode:
        print(json.dumps(measure(args.mode, args.turns, args.messages)))
        return
    for mode in ("python", "native"):
        subprocess.run([sys.executable, __file__, "--mode", mode,
                        "--turns", str(args.turns), "--messages", str(args.messages)],
                       env=os.environ, check=True)


if __name__ == "__main__":
    main()
