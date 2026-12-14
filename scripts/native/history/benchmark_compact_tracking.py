"""Time one compact_left on identical Python and native histories in an installed image."""
from __future__ import annotations

import argparse
import gc
import json
from statistics import median
from time import perf_counter_ns

from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.memory.contracts import L2Entry
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnStore


def measure(backend: str, retained: int, tracked: bool) -> float:
    if backend == "native":
        import _pal_native_resident as native
        from pal.memory.history_owner import native_history_owner_factory
        from pal.memory.native_turn_storage import native_turn_table_factory

        store = L1TurnStore(table_factory=native_turn_table_factory(native))
        memory = MemoryService(l1_store=InMemoryL1Store(store), history_owner_factory=native_history_owner_factory(native))
    else:
        memory = MemoryService()
        store = memory.l1_store.turns

    for i in range(retained + 1):
        turn_id = str(i)
        user = LLMMessageIR(MessageRole.USER, (TextPartIR("x" * 4096),), message_id=f"input-{i}")
        assistant = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),), message_id=f"reply-{i}",
                                 metadata={"conversation_timestamp": turn_id})
        memory.begin_l1_turn(turn_id, user_message=user, metadata={"conversation_tracking": tracked})
        memory.stream_l1_assistant(turn_id, assistant)
        store.replace(store.get(turn_id).settle())
        if i == 0:
            memory.history_root.promote()
            memory.begin_left_compaction("run", reason="benchmark")

    seed = L2Entry(entry_id="seed", kind="summary", scope="session", title="summary", summary="done", rendered="done")
    gc.collect()
    start = perf_counter_ns()
    result = memory.compact_left("run", seed)
    elapsed_ms = (perf_counter_ns() - start) / 1e6
    assert result.status == "committed" and not result.detail
    expected_times = {(str(i), f"reply-{i}"): str(i) for i in range(1, retained + 1)} if tracked else {}
    assert memory._conversation_times == expected_times
    assert memory._conversation_turns == {turn_id for turn_id, _ in expected_times}
    return elapsed_ms


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=("python", "native"), required=True)
    parser.add_argument("--retained", type=int, default=256)
    parser.add_argument("--samples", type=int, default=15)
    args = parser.parse_args()
    if min(args.retained, args.samples) < 1:
        parser.error("retained turns and samples must be positive")
    for tracked in (False, True):
        measure(args.backend, args.retained, tracked)
        samples = [measure(args.backend, args.retained, tracked) for _ in range(args.samples)]
        print(json.dumps({"backend": args.backend, "retained": args.retained, "tracked": tracked,
                          "samples": len(samples), "median_ms": median(samples)}), flush=True)
