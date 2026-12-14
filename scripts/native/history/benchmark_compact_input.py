"""Measure preparation of a frozen compact source on the same native history store.

Run each projector in a fresh process. Linux reports additional retained PSS
immediately after the first preparation. CPU samples exclude capture and I/O.
"""
from __future__ import annotations

import argparse
import gc
import json
from pathlib import Path
from statistics import median
from time import process_time_ns

import _pal_native_resident as native
from pal.llm.history_projection import HistoryProjection
from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, MessageRole, NativeRightMessages, TextPartIR
from pal.memory.history_owner import native_history_owner_factory
from pal.memory.native_turn_storage import native_turn_table_factory
from pal.memory.service import InMemoryL1Store, MemoryService
from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore


def pss_kib() -> int | None:
    try:
        with Path("/proc/self/smaps_rollup").open() as stream:
            return next(int(line.split()[1]) for line in stream if line.startswith("Pss:"))
    except FileNotFoundError:
        return None


def measure(projector: str, turns: int, body_bytes: int, samples: int, local_metadata: bool) -> dict:
    direct = projector == "native"
    store = L1TurnStore(table_factory=native_turn_table_factory(native))
    memory = MemoryService(l1_store=InMemoryL1Store(store), history_owner_factory=native_history_owner_factory(native))
    for i in range(turns):
        metadata = {"conversation_timestamp": str(i)} if local_metadata else {}
        user = LLMMessageIR(MessageRole.USER, (TextPartIR("x" * body_bytes),), message_id=f"u{i}", metadata=metadata)
        reply = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("ok"),), message_id=f"a{i}")
        store.append(L1TurnIR(str(i), (user, reply), L1TurnState.SETTLED))
    root = memory.history_root
    root.promote()
    shell = LLMRequestIR((), (), GenerationPolicyIR(512))
    projection = HistoryProjection(None, [], lambda messages, **_: messages,
        lambda _: {"capabilities": {"_pal_native_direct_projection": direct}}, native_settled_projection=direct)
    elapsed = []
    retained = None
    for i in range(samples + 3):
        cut = root.begin_compact(str(i), reason="benchmark")
        if i == 0:
            gc.collect()
            before = pss_kib()
        start = process_time_ns()
        source = projection.prepare_compaction_source(memory, None, cut, logical_scope_id="scope",
            preferred_endpoint_id="endpoint", preferred_model_id="model", active_turn_id="",
            strategy="openai_responses", build_request=lambda *_: shell)
        elapsed.append((process_time_ns() - start) / 1e6)
        if i == 0:
            after = pss_kib()
            if before is not None and after is not None:
                retained = after - before
        assert source.replay_request is not None
        messages = source.replay_request.messages
        assert len(messages) == turns * 2 and isinstance(messages, NativeRightMessages) == direct
        if direct:
            assert not messages.materialized
        root.cancel(str(i))
        del source, messages
    return {"projector": projector, "turns": turns, "user_body_bytes": body_bytes, "local_metadata": local_metadata,
            "samples": samples, "median_cpu_ms": round(median(elapsed[3:]), 3), "first_retained_pss_kib": retained}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--projector", choices=("python", "native"), required=True)
    parser.add_argument("--turns", type=int, default=256)
    parser.add_argument("--body-bytes", type=int, default=4096)
    parser.add_argument("--samples", type=int, default=17)
    parser.add_argument("--local-metadata", action="store_true")
    args = parser.parse_args()
    if min(args.turns, args.body_bytes, args.samples) < 1:
        parser.error("turns, body bytes and samples must be positive")
    print(json.dumps(measure(args.projector, args.turns, args.body_bytes, args.samples, args.local_metadata)))
