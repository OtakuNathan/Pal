"""Compare the former Python submission proof with the native R pin.

Both strategies use the same native table/cut owner and full request identity
manifest. The compatibility run retains its immutable Python views, so it is
not charged repeated JSON decoding. Measures prepare/validate, not cut
publication, provider latency or whole-turn throughput.
"""
from __future__ import annotations

import argparse
import json
from statistics import median
from time import perf_counter


def run(turns: int, active_messages: int, tail: int, samples: int) -> None:
    import _pal_native_resident as native
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.history_contracts import CutPosition
    from pal.memory.history_owner import native_history_owner_factory
    from pal.memory.history_root import HistoryRoot
    from pal.memory.native_submission import NativeSubmissionMessages
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore

    def message(i, j):
        return LLMMessageIR(MessageRole.USER if j % 2 == 0 else MessageRole.ASSISTANT,
                            (TextPartIR("a" * 1024),), message_id=f"{i}:{j}")

    frozen = tuple(L1TurnIR(str(i), tuple(message(i, j) for j in range(8)), L1TurnState.SETTLED)
                   for i in range(turns))
    active = L1TurnIR("active", tuple(message(turns, j) for j in range(active_messages)), L1TurnState.ACTIVE)
    store = L1TurnStore((*frozen, active), table_factory=native_turn_table_factory(native))
    root = HistoryRoot(store, incarnation="inc", owner_factory=native_history_owner_factory(native))
    root.restore_owner_state(incarnation="inc", cut=CutPosition(turns, active_messages - tail, 1, "cut"),
                             left_generation=0)
    ids = tuple(m.message_id for t in (*frozen, active) for m in t.messages)
    # Deliberately retain the active compatibility value.
    active = store.get("active")
    native_read = store._records._submission
    assert native_read is not None
    times = {mode: [] for mode in ("compatibility", "native")}
    for i in range(samples):
        for mode in (("compatibility", "native") if i % 2 == 0 else ("native", "compatibility")):
            store._records._submission = None if mode == "compatibility" else native_read
            start = perf_counter()
            proof = root.prepare_submission(ids)
            owner = root._owner_state()
            accepted = frozenset(ids)
            assert proof.required_ids.issubset(accepted)
            if mode == "compatibility":
                actual = root._closed_prefix_between(owner.cut, proof.target)
                assert actual == proof.messages and all(
                    m.message_id in accepted or m.semantic_kind == "pal_prompt_context" for m in proof.messages)
            else:
                assert isinstance(proof.messages, NativeSubmissionMessages)
                assert store.validate_native_submission(proof.messages, root._submission_fence(owner),
                    proof.target.turn_count, proof.target.intra_messages, tuple(accepted & proof.required_ids))
                assert not proof.messages.materialized
            times[mode].append((perf_counter() - start) * 1e6)
            assert len(proof.messages) == tail
    store._records._submission = native_read
    print(json.dumps({"closed_turns": turns, "active_messages": active_messages, "tail": tail,
                      "request_ids": len(ids), "samples": samples,
                      "compatibility_median_us": median(times["compatibility"]),
                      "native_median_us": median(times["native"])}))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--turns", type=int, default=256)
    parser.add_argument("--active-messages", type=int, default=512)
    parser.add_argument("--tail", type=int, default=4)
    parser.add_argument("--samples", type=int, default=200)
    args = parser.parse_args()
    if min(args.turns, args.active_messages, args.tail, args.samples) <= 0 or args.tail > args.active_messages:
        parser.error("positive workload, tail must fit active turn")
    run(args.turns, args.active_messages, args.tail, args.samples)
