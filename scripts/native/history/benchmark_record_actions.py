"""Local resident record-action benchmark on successive installed wheels.

The former native resident effect used the public Python whole-record
compatibility operations. The new route consumes owner-local publication
receipts. Neither path performs provider transport, checkpoint IO, or
complete-turn scheduling in this component benchmark.
"""
from __future__ import annotations

import argparse
import json
from statistics import median
from time import perf_counter_ns


def measure(count: int, samples: int) -> dict:
    import _pal_native_resident as native
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
    from pal.memory.native_turn_storage import native_turn_table_factory
    from pal.memory.service import InMemoryL1Store, MemoryService
    from pal.memory.turn_ir import L1TurnIR, L1TurnStore

    direct = bool(getattr(native, "HISTORY_RECORD_ACTION_ENABLED", 0))
    if direct:
        from pal.memory.contracts import L1CloseKind
    factory = native_turn_table_factory(native)
    prefix = tuple(LLMMessageIR(MessageRole.USER if i % 2 == 0 else MessageRole.ASSISTANT,
        (TextPartIR("x" * 1024),), message_id=f"m{i}",
        semantic_kind="user_request" if i % 2 == 0 else "assistant_reply") for i in range(count))
    metrics: dict[str, list[float]] = {name: [] for name in ("reply", "discard_draft", "settle", "interrupt")}
    for _ in range(samples):
        for mode in metrics:
            store = L1TurnStore((L1TurnIR("T", prefix, metadata={"conversation_tracking": True}),), table_factory=factory)
            memory = MemoryService(l1_store=InMemoryL1Store(store))
            if mode == "discard_draft":
                memory.stream_l1_assistant("T", LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("draft"),), message_id="draft"))
            start = perf_counter_ns()
            if mode == "reply":
                memory.record_conversation_reply("T", "delivered", timestamp="stamp")
            elif mode == "discard_draft":
                if direct:
                    assert memory.publish_native_l1_discard("T", "draft")
                else:
                    memory.discard_l1_assistant("T", "draft")
            elif mode == "settle":
                if direct:
                    assert memory.publish_native_l1_close("T", L1CloseKind.SETTLE)
                else:
                    memory.settle_l1_turn("T")
            elif direct:
                assert memory.publish_native_l1_close("T", L1CloseKind.INTERRUPT, reason="stop")
            else:
                memory.interrupt_l1_turn("T", reason="stop")
            metrics[mode].append((perf_counter_ns() - start) / 1e6)
            final = store.get("T")
            assert final is not None and final.messages == prefix
            if mode == "reply":
                assert final.revision == 1 and final.metadata["conversation_replies"][0]["text"] == "delivered"
            elif mode == "discard_draft":
                assert final.revision == 2 and final.state.value == "active"
            else:
                assert final.revision == 1 and final.state.value == ("settled" if mode == "settle" else "interrupted")
    return {"prefix_messages": count, "bytes_per_message": 1024, "samples": samples,
            "native_record_actions": direct, "median_ms": {name: median(values) for name, values in metrics.items()}}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--messages", type=int, nargs="+", default=(32, 256, 1024))
    parser.add_argument("--samples", type=int, default=7)
    args = parser.parse_args()
    if min(*args.messages, args.samples) <= 0:
        parser.error("positive workload sizes required")
    for count in args.messages:
        print(json.dumps(measure(count, args.samples)), flush=True)
