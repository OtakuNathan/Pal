"""Private-root resident capture+save benchmark; no live runtime is modified."""
from __future__ import annotations

import argparse
import asyncio
import importlib
import json
from pathlib import Path
import statistics
import tempfile
import time

from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
from pal.llm.serde import message_to_payload
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.persistence.journal import LegacyResidentJournalStore
from pal.memory.persistence.mapped_journal import MappedJournalStore
from pal.memory.persistence.native_journal import NativeMappedJournalStore
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
from pal.shared.json_values import thaw_json


def shell(stage: str, sequence: int, turns: list) -> dict:
    return {"schema_version": "1", "logical_coroutine_id": "pal:resident",
            "workflow_id": "pal:resident", "stage_key": stage, "sequence": sequence,
            "producer_fencing_token": 1, "runtime_spec_hash": "bench-spec",
            "modules": {"memory": {"schema_version": "1", "payload": {"l1_turns": turns}}}}


def serialize(history: L1TurnStore) -> list:
    return [{"turn_id": t.turn_id, "state": t.state.value, "revision": t.revision,
             "metadata": thaw_json(t.metadata), "messages": [message_to_payload(m) for m in t.messages]}
            for t in history.turns]


async def measure(module, roots: Path, count: int, repeats: int, mode: str) -> dict:
    root = roots / f"{count}-{mode}"
    root.mkdir()
    source = [L1TurnIR(f"t{i}", (LLMMessageIR(MessageRole.USER, (TextPartIR("e" * 10240),),
                            message_id=f"m{i}"),), state=L1TurnState.SETTLED) for i in range(count)]
    source.append(L1TurnIR.begin("active", user_text="draft prefix"))
    native_history = mode.startswith("native_revision")
    native_async = mode == "native_revision_async"
    history = L1TurnStore(source, table_factory=native_turn_table_factory(module) if native_history else None)
    if mode == "legacy":
        store = LegacyResidentJournalStore(root)
    elif mode == "portable":
        store = MappedJournalStore(root)
    else:
        store = NativeMappedJournalStore(root, module, history_delta=native_history, async_mode=native_async)

    async def save(stage):
        if native_history:
            capture = history.checkpoint_native(store.history_cursor)
            envelope = shell(stage, store.sequence + 1, [])
            if native_async:
                return await store.save_history_async(envelope, capture)
            if mode == "native_revision_thread":
                return await asyncio.to_thread(store.save_history, envelope, capture)
            return store.save_history(envelope, capture)
        return store.save(shell(stage, store.sequence + 1, serialize(history)))

    try:
        assert await save("base")
        results = {}
        for scenario in ("stage_only", "draft_change"):
            latency = []
            sizes = []
            for i in range(repeats):
                if scenario == "draft_change":
                    history.stream_assistant("active", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(f"draft {i}"),),
                                                                   message_id="draft"))
                started = time.perf_counter_ns()
                assert await save(f"{scenario}-{i}")
                latency.append((time.perf_counter_ns() - started) / 1e6)
                sizes.append(store.last_bytes)
            results[scenario] = {"median_ms": round(statistics.median(latency), 3),
                                 "max_ms": round(max(latency), 3), "median_bytes": statistics.median(sizes)}
        expected = shell(f"draft_change-{repeats - 1}", store.sequence, serialize(history))
        reader = MappedJournalStore(root, read_only=True) if mode != "legacy" else LegacyResidentJournalStore(root)
        assert reader.read() == expected
        return {"turns": count, "mode": mode, **results}
    finally:
        store.close()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repeats", type=int, default=12)
    parser.add_argument("--turns", nargs="+", type=int, default=[32, 256])
    args = parser.parse_args()
    if args.repeats <= 0 or any(turns <= 0 for turns in args.turns):
        parser.error("positive repeat and turn counts required")
    module = importlib.import_module("_pal_native_resident")
    with tempfile.TemporaryDirectory(prefix="pal-history-bench-") as temp:
        async def run():
            for count in args.turns:
                for mode in ("legacy", "portable", "native_full", "native_revision",
                             "native_revision_thread", "native_revision_async"):
                    print(json.dumps(await measure(module, Path(temp), count, args.repeats, mode)), flush=True)
        asyncio.run(run())


if __name__ == "__main__":
    main()
